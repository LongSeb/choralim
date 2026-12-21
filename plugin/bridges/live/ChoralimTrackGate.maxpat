{
  "patcher": {
    "fileversion": 1,
    "appversion": { "major": 8, "minor": 6, "revision": 0, "architecture": "x64", "modernui": 1 },
    "classnamespace": "box",
    "rect": [ 80, 80, 480, 420 ],
    "openinpresentation": 1,
    "boxes": [
      { "box": {
        "id": "title", "maxclass": "comment", "text": "Choralim track gate",
        "fontface": 1, "fontsize": 14, "patching_rect": [ 8, 12, 178, 24 ],
        "presentation": 1, "presentation_rect": [ 8, 12, 178, 24 ]
      } },
      { "box": {
        "id": "status", "maxclass": "comment", "text": "Waiting for Live",
        "patching_rect": [ 8, 48, 178, 22 ],
        "presentation": 1, "presentation_rect": [ 8, 48, 178, 22 ]
      } },
      { "box": {
        "id": "hint", "maxclass": "comment", "text": "Arm the insert separately.",
        "patching_rect": [ 8, 106, 178, 22 ],
        "presentation": 1, "presentation_rect": [ 8, 106, 178, 22 ]
      } },
      { "box": {
        "id": "input", "maxclass": "newobj", "text": "plugin~",
        "numinlets": 1, "numoutlets": 2, "outlettype": [ "signal", "signal" ],
        "patching_rect": [ 24, 196, 92, 22 ]
      } },
      { "box": {
        "id": "output", "maxclass": "newobj", "text": "plugout~",
        "numinlets": 2, "numoutlets": 2, "outlettype": [ "signal", "signal" ],
        "patching_rect": [ 24, 334, 92, 22 ]
      } },
      { "box": {
        "id": "ready", "maxclass": "newobj", "text": "live.thisdevice",
        "numinlets": 1, "numoutlets": 3, "outlettype": [ "bang", "int", "int" ],
        "patching_rect": [ 200, 196, 99, 22 ]
      } },
      { "box": {
        "id": "defer", "maxclass": "newobj", "text": "deferlow",
        "numinlets": 1, "numoutlets": 1, "outlettype": [ "" ],
        "patching_rect": [ 200, 242, 65, 22 ]
      } },
      { "box": {
        "id": "clock", "maxclass": "newobj", "text": "qmetro 50",
        "numinlets": 2, "numoutlets": 1, "outlettype": [ "bang" ],
        "patching_rect": [ 200, 288, 75, 22 ]
      } },
      { "box": {
        "id": "gate", "maxclass": "newobj", "text": "js choralim-track-gate.js",
        "numinlets": 1, "numoutlets": 1, "outlettype": [ "" ],
        "patching_rect": [ 200, 334, 162, 22 ]
      } }
    ],
    "lines": [
      { "patchline": { "source": [ "input", 0 ], "destination": [ "output", 0 ] } },
      { "patchline": { "source": [ "input", 1 ], "destination": [ "output", 1 ] } },
      { "patchline": { "source": [ "ready", 0 ], "destination": [ "defer", 0 ] } },
      { "patchline": { "source": [ "defer", 0 ], "destination": [ "clock", 0 ] } },
      { "patchline": { "source": [ "clock", 0 ], "destination": [ "gate", 0 ] } },
      { "patchline": { "source": [ "gate", 0 ], "destination": [ "status", 0 ],
        "midpoints": [ 209.5, 374, 160, 374, 160, 40, 17.5, 40 ] } }
    ],
    "dependency_cache": [
      { "name": "choralim-track-gate.js", "patcherrelativepath": ".", "type": "TEXT", "implicit": 1 }
    ],
    "autosave": 0
  }
}
