# SPDX-License-Identifier: GPL-2.0-only
"""Project the session vectors onto the registered fops and clean-room backend."""
import json
from pathlib import Path
import sys

# init includes codec creation, extradata and the first pause. The CPU FIFO has
# one allocation for both directions. Its lifetime is tested by test_vid_stream.
events = {
    "audio-open": "a", "audio-close": "c", "clock": "g", "init": "i",
    "extra": "", "pause(1,0)": "", "pause(0,0)": "s", "pause(1,1)": "p",
    "window-off": "w", "release": "r", "status": "t", "reset": "", "destroy": "",
}


def generate(spec):
    rows, cases = [], []
    for case in spec["cases"]:
        start = len(rows)
        options = case.get("options", {})
        for op, expected, state, services, *args in case["steps"]:
            inp = args[0] if args else {}
            closevp, fillblack = inp.get("flags", (0, 0))
            values = [expected, state, inp.get("slot", 0), inp.get("rc", 0),
                      inp.get("repeat", 1), inp.get("output", -1), closevp, fillblack]
            trace = "".join(events[event] for event in services)
            rows.append(f'{{OP_{op.upper()}, ' + ", ".join(map(str, values)) + f', "{trace}"}},')
        values = [start, len(rows), options.get("audio_fd", 7), options.get("init_pause_rc", 0),
                  int(options.get("extra", False)), int(options.get("malloc_fail", False)),
                  int(options.get("no_session_mutex", False))]
        cases.append('{' + json.dumps(case["name"]) + ', ' + ", ".join(map(str, values)) + '},')
    return ("static const struct step steps[] = {\n" + "\n".join(rows) + "\n};\n"
            + "static const struct scenario scenarios[] = {\n" + "\n".join(cases) + "\n};\n")


if __name__ == "__main__":
    Path(sys.argv[2]).write_text(generate(json.loads(Path(sys.argv[1]).read_text())))
