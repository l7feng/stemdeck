# -*- coding: utf-8 -*-
"""`python -m stemdeck <子命令>` 入口（等价于 `python -m stemdeck.cli`）。"""
import sys

from .cli import main

if __name__ == "__main__":
    sys.exit(main())
