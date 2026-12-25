import pytest

import flag_event


@pytest.mark.parametrize("eid, ok", [
    ("0001-59462454", True),
    ("4294967294-59941415", True),
    ("1-59462454", False),
    ("latest#0001", False),
])
def test_event_id_format(eid, ok):
    assert bool(flag_event.EVENT_ID_RE.fullmatch(eid)) is ok
