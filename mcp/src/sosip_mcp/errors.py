"""The one error type every tool turns into a ToolError with a fix hint."""

from __future__ import annotations


class SosipError(Exception):
    def __init__(self, text: str, fix: str = ""):
        super().__init__(text)
        self.text = text
        self.fix = fix

    def render(self) -> str:
        return self.text + (f"\nFix: {self.fix}" if self.fix else "")
