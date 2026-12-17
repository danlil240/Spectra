"""A backend that refuses the client (another IPC protocol version) answers the
HELLO with RESP_ERR and a reason; the client must show that reason."""

import os
import sys

import pytest

sys.path.insert(0, os.path.join(os.path.dirname(__file__), ".."))

from spectra import _protocol as P
from spectra._codec import PayloadEncoder
from spectra._errors import ConnectionError as SpectraConnectionError
from spectra._errors import ProtocolError
from spectra._session import welcome_or_raise


def _resp_err(code: int, message: str) -> dict:
    enc = PayloadEncoder()
    enc.put_u64(P.TAG_REQUEST_ID, 0)
    enc.put_u32(P.TAG_ERROR_CODE, code)
    enc.put_string(P.TAG_ERROR_MESSAGE, message)
    return {"header": {"type": P.RESP_ERR}, "payload": enc.take()}


def test_refused_handshake_shows_the_backend_reason():
    reason = "this Spectra backend speaks IPC protocol 2 and the client speaks protocol 1"
    with pytest.raises(ProtocolError) as info:
        welcome_or_raise(_resp_err(426, reason))
    assert reason in str(info.value)
    assert "426" in str(info.value)


def test_other_answers_are_still_protocol_errors():
    with pytest.raises(ProtocolError, match="Expected WELCOME"):
        welcome_or_raise({"header": {"type": P.RESP_OK}, "payload": b""})
    with pytest.raises(SpectraConnectionError):
        welcome_or_raise(None)
