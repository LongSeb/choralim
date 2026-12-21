// SPDX-License-Identifier: GPL-3.0-or-later
const test = require("node:test");
const assert = require("node:assert/strict");
const fs = require("node:fs");
const path = require("node:path");
const vm = require("node:vm");

const source = name => fs.readFileSync(path.join(__dirname, name), "utf8");
const script = new vm.Script(source("choralim-track-gate.js"));
const patch = JSON.parse(source("ChoralimTrackGate.maxpat")).patcher;

test("audio goes straight through even if JavaScript is unavailable", () => {
    const boxes = new Map(patch.boxes.map(({ box }) => [box.id, box.text]));
    const connections = patch.lines.map(({ patchline: { source, destination } }) =>
        [boxes.get(source[0]), source[1], boxes.get(destination[0]), destination[1]]);
    assert.deepEqual(connections.filter(line => line[0].includes("~") || line[2].includes("~")), [
        ["plugin~", 0, "plugout~", 0], ["plugin~", 1, "plugout~", 1]
    ]);
    const chain = ["live.thisdevice", "deferlow", "qmetro 50", "js choralim-track-gate.js"];
    for (let i = 1; i < chain.length; ++i)
        assert.ok(connections.some(([a, x, b, y]) =>
            a === chain[i - 1] && x === 0 && b === chain[i] && y === 0));
});

function fixture() {
    let id = 0;
    const make = (type, values = {}) => ({ id: ++id, type, ...values });
    const gate = () => make("DeviceParameter", {
        name: "Choralim track gate", min: 0, max: 1, is_quantized: 0, is_enabled: 1,
        automation_state: 0, value: 0
    });
    const insert = () => make("PluginDevice", {
        name: "Choralim", class_name: "PluginDevice", deviceType: 2, is_active: 1,
        parameters: [gate()]
    });
    const track = () => make("Track", {
        can_be_armed: 1, has_audio_input: 1, is_frozen: 0, arm: 1, playing_slot_index: -1,
        devices: [insert()], clip_slots: [{ clip: make("Clip", { is_recording: 0 }) }]
    });
    const a = track();
    const b = track();
    const self = make("MaxDevice", {
        class_name: "MxDeviceAudioEffect", is_active: 1, canonical_parent: a
    });
    a.devices.unshift(self);
    const song = make("Song", {
        tracks: [a, b], view: { selected_track: b }, is_playing: 1, is_counting_in: 0,
        record_mode: 1, punch_in: 0, punch_out: 0, session_automation_record: 0
    });
    const writes = [];
    const statuses = [];
    let calls = 0;
    class LiveAPI {
        constructor(callback, target) { this.goto(target); }
        goto(target) {
            ++calls;
            this.object = target.split(" ").reduce((obj, key) => obj?.[key],
                { this_device: self, live_set: song });
        }
        get id() { return this.object?.id ?? 0; }
        get type() { return this.object.type; }
        getcount(child) { return this.object[child].length; }
        get(key) {
            const value = key === "type" ? this.object.deviceType : this.object[key];
            if (value instanceof Error) throw value;
            return this.object.scalar ? value : [value];
        }
        set(key, value) {
            writes.push([this.id, key, value]);
            if (this.object.reject) throw new Error("Parameter removed");
            this.object[key] = value;
        }
    }
    const context = vm.createContext({ LiveAPI, outlet: (_, __, status) => statuses.push(status) });
    script.runInContext(context);
    assert.equal(calls, 0, "wait for live.thisdevice");
    const poll = () => {
        context.bang();
        return writes.splice(0);
    };
    return { a, b, self, song, insert, poll, statuses, device: a.devices[1], gate: a.devices[1].parameters[0] };
}

const write = (gate, value) => [gate.id, "value", value];

test("each eligible gate alternates independently, including after reordering", () => {
    const { a, gate, poll, insert, statuses } = fixture();
    assert.deepEqual(poll(), [write(gate, 0.5)]);
    const second = insert();
    second.class_name = "Vst3PluginDevice";
    second.scalar = true;
    a.devices.unshift(second);
    const other = second.parameters[0];
    assert.deepEqual(poll(), [write(other, 0.5), write(gate, 1)]);
    a.devices.reverse();
    assert.deepEqual(poll(), [write(gate, 0.5), write(other, 1)]);
    assert.equal(statuses.at(-1), "Sending pulses");
    a.arm = 0;
    assert.deepEqual(poll(), [write(gate, 0), write(other, 0)]);
    assert.equal(statuses.at(-1), "Gate closed");
    assert.deepEqual(poll(), []);
    gate.value = 1;
    assert.deepEqual(poll(), [write(gate, 0)]);
});

test("disarm, playback, count-in, bypass and ambiguous reads close an open gate", () => {
    for (const [where, key, value] of [
        ["a", "arm", 0], ["a", "arm", undefined], ["a", "arm", "1"], ["a", "arm", [1, 0]],
        ["a", "arm", new Error("removed")], ["a", "is_frozen", 1], ["a", "playing_slot_index", -2],
        ["song", "is_playing", 0], ["song", "is_counting_in", 1], ["song", "record_mode", 0],
        ["self", "is_active", 0], ["device", "is_active", 0]
    ]) {
        const f = fixture();
        f.poll();
        f[where][key] = value;
        assert.deepEqual(f.poll(), [write(f.gate, 0)], key);
    }
});

test("Arrangement respects both edges of the enabled punch region", () => {
    const { song, gate, poll } = fixture();
    Object.assign(song, { punch_in: 1, punch_out: 1, loop_start: 8, loop_length: 4 });
    for (const [time, value] of [[7.9, 0], [8, 0.5], [11.9, 1], [12, 0], [9, 0.5], [null, 0]]) {
        song.current_song_time = time;
        assert.deepEqual(poll(), [write(gate, value)]);
    }
});

test("Session needs the playing clip on the armed track to be recording", () => {
    const { a, b, song, poll, gate } = fixture();
    a.playing_slot_index = 0;
    b.clip_slots[0].clip.is_recording = 1;
    song.session_record = 1;
    assert.deepEqual(poll(), [write(gate, 0)], "Arrangement Record with a playing clip");
    song.record_mode = 0;
    assert.deepEqual(poll(), [], "other track recording");
    a.clip_slots[0].clip.is_recording = 1;
    assert.deepEqual(poll(), [write(gate, 0.5)]);
    a.arm = 0;
    assert.deepEqual(poll(), [write(gate, 0)]);
    a.arm = 1;
    assert.deepEqual(poll(), [write(gate, 0.5)]);
    delete a.clip_slots[0].clip;
    assert.deepEqual(poll(), [write(gate, 0)]);
});

test("never follows a moved insert or a previous parent", () => {
    const { a, b, self, device, poll, gate } = fixture();
    assert.deepEqual(poll(), [write(gate, 0.5)]);
    a.devices.pop();
    b.devices.push(device);
    assert.deepEqual(poll(), []);
    self.canonical_parent = b;
    b.devices.push(a.devices.pop());
    b.arm = 0;
    assert.deepEqual(poll(), [write(b.devices[0].parameters[0], 0), write(gate, 0)]);
});

test("no writes to unrelated devices, automation, unsupported tracks or mismatched gates", () => {
    for (const [where, key, value] of [
        ["a", "type", "Chain"], ["a", "has_audio_input", 0], ["a", "can_be_armed", 0],
        ["song", "session_automation_record", 1], ["device", "name", "Choralim Copy"],
        ["device", "deviceType", 1], ["device", "class_name", "AuPluginDevice"],
        ["device", "class_name", "AudioEffectGroupDevice"], ["gate", "name", "Choralim track gate 2"],
        ["gate", "name", "Device On"], ["gate", "max", 100], ["gate", "min", -1],
        ["gate", "is_enabled", 0], ["gate", "automation_state", 1], ["gate", "automation_state", 2],
        ["gate", "is_quantized", 1], ["gate", "id", 0]
    ]) {
        const f = fixture();
        f[where][key] = value;
        assert.deepEqual(f.poll(), [], key);
    }
});

test("a failed parameter write does not interrupt another insert", () => {
    const { a, gate, insert, poll } = fixture();
    gate.reject = true;
    const other = insert();
    a.devices.push(other);
    assert.deepEqual(poll(), [write(gate, 0.5), write(other.parameters[0], 0.5)]);
    gate.reject = false;
    assert.deepEqual(poll(), [write(gate, 0.5), write(other.parameters[0], 1)]);
});
