"""Pure-CPU C++17 Hex Search Engine 2.0: Python orchestration, evaluation, and interactive GUI."""

__version__ = "2.0"

from .battle import BattleReferee, export_sgf, format_algebraic, parse_user_move
from .evaluation import aggregate, evaluate, move_budget, replay
from .native import EngineError, NativeProcess, build, environment, executable_default
from .referee import Board, Colour, Referee, parse_board

__all__ = [
    "BattleReferee",
    "Board",
    "Colour",
    "EngineError",
    "NativeProcess",
    "Referee",
    "aggregate",
    "build",
    "environment",
    "evaluate",
    "executable_default",
    "export_sgf",
    "format_algebraic",
    "move_budget",
    "parse_board",
    "parse_user_move",
    "replay",
]
