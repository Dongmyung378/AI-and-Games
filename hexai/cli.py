"""Standard-library entry point for builds, reproducible matches and inspection."""
from __future__ import annotations

import argparse
import json
from pathlib import Path
import random
import statistics
import subprocess
import sys
import time

from .battle import run_battle
from .evaluation import (aggregate, atomic_json, canonical, evaluate, load_manifest,
                         manifest_hash, participant_command, percentile, replay)
from .native import (ROOT, NativeProcess, _pgo_training_positions, build,
                     environment, executable_default, resolve_compiler, sha256)
from .referee import Colour, Referee, parse_board


def search_arguments(parser):
    parser.add_argument("--executable", type=Path, default=executable_default())
    parser.add_argument("--policy", choices=["ucb", "ts", "rave_ucb", "rave_ts", "legacy_ts", "grave_ucb", "grave_ts"], default="grave_ucb")
    parser.add_argument("--seed", type=int, default=378)
    parser.add_argument("--workers", type=int, default=1)
    group = parser.add_mutually_exclusive_group()
    group.add_argument("--iterations", type=int, default=None)
    group.add_argument("--seconds", type=float, default=None)
    parser.add_argument("--game-seconds", type=float, default=300)
    parser.add_argument("--timeout", type=float, default=30)
    parser.add_argument("--node-cap", type=int, default=200000)
    parser.add_argument("--memory-mb", type=int, default=128)
    parser.add_argument("--bridge", type=int, choices=[0, 1], default=1)
    parser.add_argument("--ordering", type=int, choices=[0, 1], default=1)
    parser.add_argument("--tactics", type=int, choices=[0, 1], default=1)
    parser.add_argument("--win-check", type=int, choices=[0, 1], default=1)
    parser.add_argument("--block-check", type=int, choices=[0, 1], default=1)
    parser.add_argument("--swap", type=int, choices=[0, 1], default=1)
    parser.add_argument("--rave-k", type=float, default=1000)
    parser.add_argument("--rave-bias", type=float, default=None)
    parser.add_argument("--grave-ref", type=int, default=None)
    parser.add_argument("--exploration", type=float, default=None)
    parser.add_argument("--expand-threshold", type=int, default=None)
    parser.add_argument("--prior-weight", type=float, default=None)
    parser.add_argument("--lgr", type=int, choices=[0, 1], default=None)
    parser.add_argument("--prune-dead", type=int, choices=[0, 1], default=None)
    parser.add_argument("--tree-reuse", type=int, choices=[0, 1], default=None)
    parser.add_argument("--solver", type=int, choices=[0, 1], default=None)
    parser.add_argument("--two-dist", type=int, choices=[0, 1], default=None)
    parser.add_argument("--shared-tree", type=int, choices=[0, 1], default=None)
    parser.add_argument("--pat-prior", type=int, choices=[0, 1], default=None)
    parser.add_argument("--pat-rollout", type=int, choices=[0, 1], default=None)
    parser.add_argument("--pat12-pb", type=int, choices=[0, 1], default=None)
    parser.add_argument("--pat12-temp", type=float, default=None)
    parser.add_argument("--pb-c", type=float, default=None)
    parser.add_argument("--pat-temp", type=float, default=None)
    parser.add_argument("--bitboard", type=int, choices=[0, 1], default=None)
    parser.add_argument("--batched-amaf", type=int, choices=[0, 1], default=None)
    parser.add_argument("--prog-widen", type=int, choices=[0, 1], default=None)
    parser.add_argument("--pw-min", type=int, default=None)
    parser.add_argument("--pw-c", type=float, default=None)
    parser.add_argument("--fast-beta", type=int, choices=[0, 1], default=None)
    parser.add_argument("--swindle", type=int, choices=[0, 1], default=None)
    parser.add_argument("--elec", type=int, choices=[0, 1], default=None)
    parser.add_argument("--tenuki", type=int, choices=[0, 1], default=None)
    parser.add_argument("--lgr-prob", type=float, default=None)
    parser.add_argument("--vc-edge3", type=int, choices=[0, 1], default=None)
    parser.add_argument("--double-vc", type=int, choices=[0, 1], default=None)
    parser.add_argument("--ab-solver", type=int, choices=[0, 1], default=None)
    parser.add_argument("--ab-tt", type=int, choices=[0, 1], default=None)
    parser.add_argument("--vc-semi", type=int, choices=[0, 1], default=None)
    parser.add_argument("--elec-val", type=int, choices=[0, 1], default=None)
    parser.add_argument("--hsearch", type=int, choices=[0, 1], default=None)
    parser.add_argument("--ice", type=int, choices=[0, 1], default=None)
    parser.add_argument("--ice-vuln", type=int, choices=[0, 1], default=None)
    parser.add_argument("--ice-depth", type=int, default=None)
    parser.add_argument("--hs-empty-edge3", type=int, choices=[0, 1], default=None)
    parser.add_argument("--early-stop", type=int, choices=[0, 1], default=None)
    parser.add_argument("--knowledge", type=int, choices=[0, 1], default=None)
    parser.add_argument("--kn-thresh", type=int, default=None)
    parser.add_argument("--kn-ops", type=int, default=None)
    parser.add_argument("--prior-span", type=float, default=None)
    parser.add_argument("--opening-book", type=int, choices=[0, 1], default=None)


def predict(args):
    board = parse_board(args.board)
    if board.size != 11:
        raise ValueError("Only 11x11 Hex boards are supported.")
    if args.turn < 1:
        raise ValueError("turn must be at least 1.")
    participant = {"policy": args.policy, "bridge": bool(args.bridge), "ordering": bool(args.ordering),
                   "swap": bool(args.swap), "tactics": bool(args.tactics), "rave_k": args.rave_k,
                   "win_check": bool(args.win_check), "block_check": bool(args.block_check)}
    for key in ("rave_bias", "grave_ref", "exploration", "expand_threshold", "prior_weight",
                "prior_span", "pat_temp", "pat12_temp", "pb_c", "pw_min", "pw_c", "fast_beta", "lgr_prob",
                "ice_depth", "kn_thresh", "kn_ops"):
        value = getattr(args, key, None)
        if value is not None:
            participant[key] = value
    for key in ("lgr", "prune_dead", "tree_reuse", "solver", "two_dist", "shared_tree",
                "pat_prior", "pat_rollout", "pat12_pb", "opening_book", "bitboard", "batched_amaf",
                "prog_widen", "swindle", "elec", "tenuki", "vc_edge3", "double_vc",
                "ab_solver", "ab_tt", "vc_semi", "elec_val", "hsearch",
                "ice", "ice_vuln", "hs_empty_edge3", "early_stop", "knowledge"):
        value = getattr(args, key, None)
        if value is not None:
            participant[key] = bool(value)
    budget = {"mode": "time" if args.seconds is not None else "iterations", "workers": args.workers,
              "game_seconds": args.game_seconds, "node_cap": args.node_cap, "memory_mb": args.memory_mb}
    if args.seconds is not None:
        budget["seconds"] = args.seconds
    else:
        budget["iterations"] = args.iterations if args.iterations is not None else 2000
    command = participant_command(participant, budget, {"seed": args.seed}, args.colour, args.executable)
    message = f"V2;{args.colour};{board.size};START;;{args.board};{args.turn}"
    with NativeProcess(command) as engine:
        move, elapsed = engine.request(message, args.timeout)
    return {"move": list(move), "response_seconds": elapsed, "telemetry": engine.telemetry,
            "command": command, "executable_sha256": sha256(args.executable)}


def benchmark_fixtures(size):
    """Three frozen, legal, nonterminal positions; disabling tactics avoids shortcuts."""
    fixtures = []
    for name, plies in (("opening", 1), ("middle", max(2, size * size // 3)),
                        ("late", max(3, 2 * size * size // 3))):
        plies = min(plies, size * size - 2)
        for attempt in range(1000):
            state = Referee(size, "red", "blue")
            randomizer = random.Random(90378 + attempt)
            choices = [(x, y) for x in range(size) for y in range(size)]
            randomizer.shuffle(choices)
            trace = []
            for move in choices[:plies]:
                trace.append(list(move))
                state.play(move)
                if state.winner:
                    break
            if not state.winner:
                fixtures.append({"id": name, "board": state.board_text(),
                                 "colour": Colour.get_char(state.colour), "turn": state.turn,
                                 "previous_move": list(state.previous_move), "legal_trace": trace,
                                 "construction_seed": 90378 + attempt})
                break
        else:
            raise ValueError("Could not construct a nonterminal benchmark fixture.")
    return fixtures


def validate_fixtures(fixtures):
    if not isinstance(fixtures, list) or not fixtures:
        raise ValueError("Benchmark fixtures must be a nonempty list.")
    identifiers = set()
    for fixture in fixtures:
        identifier = fixture.get("id")
        if not isinstance(identifier, str) or not identifier or identifier in identifiers:
            raise ValueError("Each benchmark fixture needs a unique nonempty id.")
        identifiers.add(identifier)
        board = parse_board(fixture["board"])
        if any(board.has_ended(colour) for colour in (Colour.RED, Colour.BLUE)):
            raise ValueError("Benchmark fixtures must not already contain a winner.")
        if fixture.get("colour") not in {"R", "B"} or type(fixture.get("turn")) is not int or fixture["turn"] < 2:
            raise ValueError("Benchmark colour or turn is invalid; an empty-board shortcut is unsuitable.")
        if "legal_trace" in fixture:
            state = Referee(board.size, "red", "blue")
            for move in fixture["legal_trace"]:
                state.play(tuple(move))
            if state.board_text() != fixture["board"] or state.turn != fixture["turn"] or Colour.get_char(state.colour) != fixture["colour"]:
                raise ValueError("Benchmark fixture does not match its legal trace.")
    return fixtures


def benchmark(args):
    if args.repeats < 1 or args.iterations < 1 or any(worker < 1 for worker in args.workers):
        raise ValueError("Benchmark repeats, iterations and workers must be positive.")
    if getattr(args, "fixtures", None):
        payload = json.loads(args.fixtures.read_text(encoding="utf-8"))
        fixtures = payload.get("fixtures", payload) if isinstance(payload, dict) else payload
    elif args.board:
        fixtures = [{"id": "custom", "board": args.board, "colour": args.colour,
                     "turn": args.turn, "previous_move": None}]
    else:
        fixtures = benchmark_fixtures(args.board_size)
    validate_fixtures(fixtures)
    records = []
    for workers in args.workers:
        for fixture in fixtures:
          for trial in range(args.repeats):
            board = parse_board(fixture["board"])
            command = participant_command({"policy": args.policy, "swap": False, "tactics": False, "rave_k": args.rave_k},
                                          {"mode": "iterations", "iterations": args.iterations,
                                           "workers": workers, "node_cap": args.node_cap, "game_seconds": 300},
                                          {"seed": args.seed + trial}, fixture["colour"], args.executable)
            previous = fixture.get("previous_move")
            action, move_text = ("CHANGE", ",".join(map(str, previous))) if previous is not None else ("START", "")
            message = f"V2;{fixture['colour']};{board.size};{action};{move_text};{fixture['board']};{fixture['turn']}"
            with NativeProcess(command) as engine:
                move, elapsed = engine.request(message, args.timeout)
            telemetry = [item for item in engine.telemetry if isinstance(item, dict) and item.get("kind") == "hex_search_move"]
            iterations = sum(item.get("iterations", 0) for item in telemetry)
            native_seconds = sum(item.get("seconds", 0) for item in telemetry)
            records.append({"fixture_id": fixture["id"], "workers": workers, "trial": trial, "seed": args.seed + trial,
                            "move": list(move), "response_seconds": elapsed,
                            "completed_iterations": iterations,
                            "iterations_per_second_external": iterations / elapsed if elapsed else None,
                            "native_search_seconds": native_seconds,
                            "iterations_per_second_native": iterations / native_seconds if native_seconds else None,
                            "process_peak_rss_bytes": engine.peak_rss_bytes,
                            "telemetry": telemetry, "command": command, "message": message})
    summaries = []
    for fixture in fixtures:
      for workers in args.workers:
        values = [record for record in records if record["workers"] == workers and record["fixture_id"] == fixture["id"]]
        memory = [item["process_peak_rss_bytes"] for item in values if item["process_peak_rss_bytes"] is not None]
        summaries.append({"fixture_id": fixture["id"], "workers": workers,
                          "median_response_seconds": statistics.median(item["response_seconds"] for item in values),
                          "p95_response_seconds": percentile([item["response_seconds"] for item in values], .95),
                          "median_iterations_per_second": statistics.median(item["iterations_per_second_external"] for item in values if item["iterations_per_second_external"] is not None),
                          "median_native_search_seconds": statistics.median(item["native_search_seconds"] for item in values),
                          "median_native_iterations_per_second": statistics.median(item["iterations_per_second_native"] for item in values if item["iterations_per_second_native"] is not None),
                          "max_process_peak_rss_bytes": max(memory) if memory else None,
                          "memory_measurements_available": len(memory),
                          "all_exact_iteration_budget": all(item["completed_iterations"] == args.iterations for item in values)})
    report = {"schema_version": 1, "environment": environment(), "executable_sha256": sha256(args.executable),
              "fixtures": fixtures, "fixtures_sha256": manifest_hash(fixtures),
              "iterations_per_move": args.iterations, "repeats": args.repeats,
              "summaries": summaries, "trials": records,
              "scope": "Equal total iteration budgets on named nonterminal snapshots. Swap and instant tactical shortcuts are disabled for measurement. Throughput is not playing strength. Report each position and environment separately. Peak RSS includes native workers, not the Python driver. Unavailable RSS is null, never a measured zero."}
    atomic_json(args.output, report)
    return report


def scaling_benchmark(args):
    if args.seconds <= 0 or any(worker < 1 for worker in args.workers):
        raise ValueError("Scaling seconds and worker counts must be positive.")
    positions = _pgo_training_positions()
    extra = args.extra.split() if args.extra and args.extra.strip() else []
    rows = []
    base_ips = None
    for workers in args.workers:
        cmd = [
            str(args.executable), "--policy", args.policy, "--seed", str(args.seed),
            "--workers", str(workers), "--seconds", str(args.seconds),
            "--node-cap", str(args.node_cap), "--memory-mb", str(args.memory_mb),
            "--shared-tree", "1", "--solver", "1", "--two-dist", "1",
            "--pat-prior", "1", "--tactics", "0", "--swap", "0",
            "--tree-reuse", "0",
        ] + extra
        per_pos = []
        tot_it, tot_s = 0, 0.0
        with NativeProcess(cmd) as eng:
            for name, col, turn, last, bstr in positions:
                eng.request(f"V2;{col};11;CHANGE;{last};{bstr};{turn}", max(10.0, args.seconds * 10.0))
        moves = [m for m in eng.telemetry if isinstance(m, dict) and m.get("kind") == "hex_search_move"]
        for (name, _, _, _, _), m in zip(positions, moves):
            it = int(m.get("iterations", 0))
            sec = float(m.get("seconds", 0.0))
            tot_it += it
            tot_s += sec
            per_pos.append({
                "position": name,
                "iterations": it,
                "seconds": round(sec, 4),
                "iterations_per_second": round(it / sec, 1) if sec > 0 else 0.0,
                "nodes": int(m.get("nodes", 0)),
            })
        ips = tot_it / tot_s if tot_s > 0 else 0.0
        if base_ips is None:
            base_ips = ips if workers == 1 else None
        speedup = (ips / base_ips) if (base_ips and base_ips > 0) else None
        eff = (speedup / workers * 100.0) if speedup is not None else None
        rows.append({
            "workers": workers,
            "iterations": tot_it,
            "seconds": round(tot_s, 4),
            "iterations_per_second": round(ips, 1),
            "speedup_vs_1t": round(speedup, 3) if speedup is not None else None,
            "scaling_efficiency_pct": round(eff, 1) if eff is not None else None,
            "positions": per_pos,
        })
    report = {
        "schema_version": 1,
        "kind": "hex_search_scaling",
        "environment": environment(),
        "executable": str(args.executable),
        "executable_sha256": sha256(args.executable),
        "policy": args.policy,
        "seconds_per_position": args.seconds,
        "node_cap": args.node_cap,
        "memory_mb": args.memory_mb,
        "results": rows,
    }
    if args.output:
        atomic_json(args.output, report)
    return report


def main(argv=None):
    parser = argparse.ArgumentParser(prog="python -m hexai", description=__doc__)
    subs = parser.add_subparsers(dest="command", required=True)
    doctor = subs.add_parser("doctor", help="Inspect platform, CPU allocation and compiler availability.")
    doctor.add_argument("--compiler")
    builder = subs.add_parser("build", help="Build the reviewed source without replacing historical files.")
    builder.add_argument("--source", type=Path)
    builder.add_argument("--output", type=Path)
    builder.add_argument("--compiler")
    builder.add_argument("--opt", choices=["portable", "native", "pgo"], default="portable",
                         help="Optimization profile: portable (-O3), native (-march=native -flto), or pgo (2-stage PGO).")
    runner = subs.add_parser("evaluate", help="Sequential frozen-manifest evaluation with per-game checkpoints.")
    runner.add_argument("--config", type=Path, required=True)
    runner.add_argument("--output", type=Path, required=True)
    runner.add_argument("--executable", type=Path, default=executable_default())
    runner.add_argument("--shard-index", type=int, default=0)
    runner.add_argument("--shard-count", type=int, default=1)
    runner.add_argument("--resume", action="store_true")
    runner.add_argument("--max-wall-seconds", type=float, help="Stop between games before the session deadline; completed games are checkpointed.")
    runner.add_argument("--checkpoint-margin-seconds", type=float, default=60)
    collector = subs.add_parser("aggregate", help="Join exact-manifest shards and retain per-environment results.")
    collector.add_argument("--inputs", nargs="+", type=Path, required=True)
    collector.add_argument("--output", type=Path, required=True)
    collector.add_argument("--require-complete", action="store_true")
    predictor = subs.add_parser("predict", help="Inspect one native search and its telemetry.")
    search_arguments(predictor)
    predictor.add_argument("--board", required=True)
    predictor.add_argument("--colour", choices=["R", "B"], required=True)
    predictor.add_argument("--turn", type=int, required=True)
    tester = subs.add_parser("benchmark", help="Measure worker scaling for an equal total iteration budget.")
    tester.add_argument("--executable", type=Path, default=executable_default())
    tester.add_argument("--workers", nargs="+", type=int, default=[1, 2, 4, 8])
    tester.add_argument("--iterations", type=int, default=10000)
    tester.add_argument("--repeats", type=int, default=3)
    tester.add_argument("--board-size", type=int, choices=[11], default=11)
    tester.add_argument("--board")
    tester.add_argument("--fixtures", type=Path, help="JSON list (or object with fixtures key) of frozen benchmark positions.")
    tester.add_argument("--colour", choices=["R", "B"], default="B")
    tester.add_argument("--turn", type=int, default=2)
    tester.add_argument("--policy", choices=["ucb", "ts", "rave_ucb", "rave_ts", "legacy_ts", "grave_ucb", "grave_ts"], default="grave_ucb")
    tester.add_argument("--seed", type=int, default=378)
    tester.add_argument("--node-cap", type=int, default=60000)
    tester.add_argument("--rave-k", type=float, default=1000)
    tester.add_argument("--timeout", type=float, default=60)
    tester.add_argument("--output", type=Path, required=True)
    scaler = subs.add_parser("scaling", help="Measure 1T-12T shared-tree scaling throughput on fixed 11x11 positions.")
    scaler.add_argument("--executable", type=Path, default=executable_default())
    scaler.add_argument("--workers", nargs="+", type=int, default=[1, 2, 4, 8, 12])
    scaler.add_argument("--seconds", type=float, default=0.4)
    scaler.add_argument("--policy", choices=["ucb", "ts", "rave_ucb", "rave_ts", "legacy_ts", "grave_ucb", "grave_ts"], default="grave_ucb")
    scaler.add_argument("--seed", type=int, default=378)
    scaler.add_argument("--node-cap", type=int, default=500000)
    scaler.add_argument("--memory-mb", type=int, default=256)
    scaler.add_argument("--extra", default="")
    scaler.add_argument("--output", type=Path)
    playback = subs.add_parser("replay", help="Verify every saved move and the recorded winner.")
    playback.add_argument("--input", type=Path, required=True)
    validator = subs.add_parser("validate", help="Validate final seeds are disjoint from development seeds.")
    validator.add_argument("--config", type=Path, required=True)
    validator.add_argument("--development", nargs="*", type=Path, default=[])
    def add_battle_arguments(p, default_mode="human", default_opp="Human", default_side="second", default_seconds=None, default_workers=8, default_save_dir=Path(".local/games")):
        p.add_argument("--executable", type=Path, default=executable_default())
        p.add_argument("--mode", choices=["human", "pvp", "online"], default=default_mode, help="human: Play vs AI; pvp: Local Human vs Human; online: Online bot bridge.")
        p.add_argument("--opponent", default=default_opp)
        p.add_argument("--side", default=default_side, help="AI side: first|second|red|blue|black|white")
        p.add_argument("--board-size", type=int, choices=[11], default=11)
        p.add_argument("--policy", choices=["grave_ucb", "grave_ts", "rave_ts"], default="grave_ucb")
        p.add_argument("--workers", type=int, default=default_workers)
        p.add_argument("--game-seconds", type=float, default=300.0, help="Adaptive V3 total clock per game (default 300s).")
        p.add_argument("--expected-moves", type=int, default=32, help="Expected AI moves per game for V3 clock pacing.")
        p.add_argument("--seconds", type=float, default=default_seconds, help="Optional fixed seconds per move (overrides V3 clock).")
        p.add_argument("--node-cap", type=int, default=24000000)
        p.add_argument("--memory-mb", type=int, default=1536)
        p.add_argument("--pat-temp", type=float, default=0.35)
        p.add_argument("--swap", type=int, choices=[0, 1], default=1)
        p.add_argument("--swap-rule", choices=["swap_pieces", "swap_sides"], default="swap_pieces")
        p.add_argument("--seed", type=int, default=378)
        p.add_argument("--lang", choices=["en", "ko"], default="en", help="Initial GUI language (en or ko).")
        p.add_argument("--save-dir", type=Path, default=default_save_dir)

    player = subs.add_parser("play", help="Play directly against Hex-Search 2.0 in a customizable visual GUI.")
    add_battle_arguments(player, default_mode="human", default_opp="Human", default_side="second", default_seconds=2.0, default_workers=4, default_save_dir=Path(".local/games"))
    guier = subs.add_parser("gui", help="Visual 11x11 Hex GUI (Play vs AI or Local 2-Player).")
    add_battle_arguments(guier, default_mode="human", default_opp="Human", default_side="second", default_seconds=None, default_workers=12, default_save_dir=Path(".local/games"))
    battler = subs.add_parser("battle", help="Interactive CLI battle assistant with SGF/JSON match logging.")
    add_battle_arguments(battler, default_mode="online", default_opp="MoHex 6", default_side="first", default_seconds=None, default_workers=12, default_save_dir=Path("reports/online_battles"))
    battler.add_argument("--gui", action="store_true", help="Launch visual Tkinter GUI board.")
    args = parser.parse_args(argv)
    try:
        if args.command in {"play", "gui"} or (args.command == "battle" and getattr(args, "gui", False)):
            from .battle_gui import run_battle_gui
            run_battle_gui(args)
            return 0
        if args.command == "battle":
            run_battle(args)
            return 0
        if args.command == "doctor":
            info = environment()
            try:
                compiler = resolve_compiler(args.compiler)
                version = subprocess.run(compiler + ["--version"], capture_output=True, text=True, timeout=20)
                info["compiler"] = {"command": compiler, "version": version.stdout.strip()}
            except ValueError as error:
                info["compiler"] = {"error": str(error)}
            result = info
        elif args.command == "build":
            result = build(args.source, args.output, args.compiler, opt=args.opt)
        elif args.command == "scaling":
            result = scaling_benchmark(args)
        elif args.command == "evaluate":
            result = evaluate(args.config, args.output, args.executable, args.shard_index, args.shard_count, args.resume,
                              args.max_wall_seconds, args.checkpoint_margin_seconds)
        elif args.command == "aggregate":
            result = aggregate(args.inputs, args.output, args.require_complete)
        elif args.command == "predict":
            result = predict(args)
        elif args.command == "benchmark":
            result = benchmark(args)
        elif args.command == "replay":
            result = replay(json.loads(args.input.read_text(encoding="utf-8")))
        else:
            config = load_manifest(args.config)
            for path in args.development:
                development = load_manifest(path)
                if config["split"] != "final" or development["split"] != "development":
                    raise ValueError("Disjointness check requires final config and development manifests.")
                for key in ("seed", "opening_seed"):
                    if {game[key] for game in config["games"]} & {game[key] for game in development["games"]}:
                        raise ValueError("Final and development " + key + " overlap.")
            result = {"valid": True, "games": len(config["games"]), "disjoint_development_manifests": len(args.development)}
        print(json.dumps(result, indent=2, ensure_ascii=True))
        return 0
    except (ValueError, RuntimeError, OSError, subprocess.SubprocessError) as error:
        print(json.dumps({"error": str(error)}, ensure_ascii=True), file=sys.stderr)
        return 2
