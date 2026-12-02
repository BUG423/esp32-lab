"""Provider ports: replace any stage without depending on FastAPI or a board."""
from dataclasses import dataclass
from typing import Awaitable, Callable


@dataclass(frozen=True)
class VoicePipeline:
    transcribe: Callable[[bytes, int], Awaitable[str]]
    chat: Callable[[list[dict], str], Awaitable[str]]
    synthesize: Callable[..., Awaitable[bytes]]
    output_sample_rate: Callable[[], int] = lambda: 24000
