// SPDX-License-Identifier: GPL-3.0-or-later
// Max's classic js engine (ES5). Only bang, from the low-priority qmetro,
// touches Live. The audio patch cords are independent of this script.
inlets = 1;
outlets = 1;

var trackPath = "this_device canonical_parent";
var cursors = {};
var pulses = {};
var lastStatus = "";

// Reuse a bounded set of LiveAPI objects, but resolve paths on every poll.
// Mode 0 otherwise follows a moved device, even to a different track.
function at(role, path) {
    var api = cursors[role];
    if (api) api.goto(path);
    else api = cursors[role] = new LiveAPI(null, path);
    if (!(api.id > 0)) throw new Error("Missing Live object");
    return api;
}

function read(api, property) {
    var value = api.get(property);
    if (Array.isArray(value)) value = value.length === 1 ? value[0] : null;
    return value;
}

function insidePunch(song) {
    var punchIn = read(song, "punch_in");
    var punchOut = read(song, "punch_out");
    if (punchIn === 0 && punchOut === 0) return true;
    var time = read(song, "current_song_time");
    var start = read(song, "loop_start");
    var length = read(song, "loop_length");
    return typeof time === "number" && isFinite(time) &&
        typeof start === "number" && isFinite(start) &&
        typeof length === "number" && isFinite(length) && length > 0 &&
        (punchIn === 0 || (punchIn === 1 && time >= start)) &&
        (punchOut === 0 || (punchOut === 1 && time < start + length));
}

function recording(track, song) {
    if (read(at("self", "this_device"), "is_active") !== 1 ||
        read(track, "arm") !== 1 || read(track, "is_frozen") !== 0 ||
        read(song, "is_playing") !== 1 || read(song, "is_counting_in") !== 0)
        return false;

    var slot = read(track, "playing_slot_index");
    var arrangement = read(song, "record_mode");
    if (slot === -1) return arrangement === 1 && insidePunch(song);

    // Session Record is global. Only the actual playing clip on this track
    // counts. Avoid recording the pulses during Session-to-Arrangement capture.
    if (arrangement !== 0 || typeof slot !== "number" || slot < 0 ||
        slot % 1 !== 0 || slot >= track.getcount("clip_slots")) return false;
    var clip = at("clip", trackPath + " clip_slots " + slot + " clip");
    return clip.type === "Clip" && read(clip, "is_recording") === 1;
}

function updateDevice(path, allow, next) {
    var device = at("device", path);
    var kind = read(device, "class_name");
    if ((kind !== "PluginDevice" && kind !== "Vst3PluginDevice") ||
        read(device, "type") !== 2 || read(device, "name") !== "Choralim") return;

    var active = allow && read(device, "is_active") === 1;
    var count = device.getcount("parameters");
    for (var i = 0; i < count; ++i) {
        var gate = at("parameter", path + " parameters " + i);
        if (gate.type !== "DeviceParameter" || read(gate, "name") !== "Choralim track gate" ||
            read(gate, "min") !== 0 || read(gate, "max") !== 1 ||
            read(gate, "is_quantized") !== 0 || read(gate, "is_enabled") !== 1 ||
            read(gate, "automation_state") !== 0) continue;

        var id = gate.id;
        var previous = pulses[id];
        if (previous === undefined) previous = read(gate, "value");
        var value = active ? (previous === 0.5 ? 1 : 0.5) : 0;
        // Avoid repeatedly touching an idle Set. Send an initial denial and
        // restore zero if the host changes the value between polls.
        if (active || pulses[id] !== 0 || read(gate, "value") !== 0)
            gate.set("value", value);
        next[id] = value;
    }
}

function poll(next) {
    var track = at("track", trackPath);
    if (track.type !== "Track" || read(track, "has_audio_input") !== 1 ||
        read(track, "can_be_armed") !== 1) return "Use an audio track";

    var song = at("song", "live_set");
    if (read(song, "session_automation_record") !== 0) return "Check Automation Arm";
    var allow = false;
    try {
        allow = recording(track, song);
    } catch (error) {
        // A disappearing clip or failed transport read denies this poll.
    }

    var count = track.getcount("devices");
    var failed = false;
    for (var i = 0; i < count; ++i) {
        try {
            updateDevice(trackPath + " devices " + i, allow, next);
        } catch (error) {
            // An unavailable insert must not starve a second instance.
            failed = true;
        }
    }
    if (failed) return "Check device chain";
    var ids = Object.keys(next);
    if (!ids.length) return "No writable gate";
    for (var j = 0; j < ids.length; ++j)
        if (next[ids[j]] > 0) return "Sending pulses";
    return "Gate closed";
}

function bang() {
    var next = {};
    var status;
    try {
        status = poll(next);
    } catch (error) {
        status = "Live API unavailable";
    }
    pulses = next;
    if (status !== lastStatus) outlet(0, "set", status);
    lastStatus = status;
}
