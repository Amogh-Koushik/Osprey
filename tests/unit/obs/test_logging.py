import json
import logging

from osprey.obs.logging import JsonFormatter


def test_formats_a_record_as_one_json_object_with_its_extra_fields() -> None:
    record = logging.LogRecord("osprey.corpus", logging.INFO, __file__, 1, "built %s", ("S",), None)
    record.passages = 42
    line = JsonFormatter().format(record)
    data = json.loads(line)
    assert data["message"] == "built S"
    assert data["level"] == "INFO"
    assert data["logger"] == "osprey.corpus"
    assert data["passages"] == 42
    assert "time" in data
