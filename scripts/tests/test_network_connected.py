"""Check that the device activates once the network is up, whatever it was doing.

Compiles the real Application::HandleNetworkConnectedEvent and the real
transition table against mocks.
"""

import os
import shlex
import shutil
import subprocess
import tempfile
import unittest
from pathlib import Path

from test_startup_wake_word_hint import definition


ROOT = Path(__file__).resolve().parents[2]

PLATFORM = r'''
#include <cassert>
#include <cstddef>
#include <initializer_list>

#define ESP_LOGI(...) ((void)0)
#define ESP_LOGW(...) ((void)0)

enum DeviceState {
    kDeviceStateUnknown, kDeviceStateStarting, kDeviceStateWifiConfiguring, kDeviceStateIdle,
    kDeviceStateConnecting, kDeviceStateListening, kDeviceStateSpeaking, kDeviceStateNotifying,
    kDeviceStateUpgrading, kDeviceStateActivating, kDeviceStateAudioTesting, kDeviceStateFatalError,
};

struct DeviceStateMachine {
    bool IsValidTransition(DeviceState from, DeviceState to) const;
};

// The recording is queued for playback when the test ends, as in AudioService.
struct AudioService {
    bool testing = false;
    int recorded = 0;
    int queued = 0;
    void EnableAudioTesting(bool enable) {
        testing = enable;
        if (!enable) {
            queued = recorded;
            recorded = 0;
        }
    }
    void ResetDecoder() { queued = recorded = 0; }
};

struct Display { void UpdateStatusBar(bool) {} };
struct Board {
    Display display;
    static Board& GetInstance() { static Board board; return board; }
    Display* GetDisplay() { return &display; }
};

using TaskHandle_t = void*;
int tasks = 0;
void xTaskCreate(void (*)(void*), const char*, int, void*, int, TaskHandle_t* handle) {
    ++tasks;
    *handle = &tasks;
}
void vTaskDelete(void*) {}

struct Application {
    DeviceStateMachine machine;
    DeviceState state = kDeviceStateUnknown;
    AudioService audio_service_;
    TaskHandle_t activation_task_handle_ = nullptr;
    DeviceState GetDeviceState() const { return state; }
    bool SetDeviceState(DeviceState next) {
        if (state != next && !machine.IsValidTransition(state, next)) return false;
        state = next;
        return true;
    }
    void ActivationTask() {}
    void HandleNetworkConnectedEvent();
};
'''

CHECKS = r'''
int main() {
    for (auto from : {kDeviceStateStarting, kDeviceStateWifiConfiguring}) {
        Application app;
        app.state = from;
        tasks = 0;
        app.HandleNetworkConnectedEvent();
        assert(app.state == kDeviceStateActivating);
        assert(tasks == 1);
    }

    // The microphone test is on when Wi-Fi setup finishes.
    {
        Application app;
        app.state = kDeviceStateAudioTesting;
        app.audio_service_.testing = true;
        app.audio_service_.recorded = 5;
        tasks = 0;
        app.HandleNetworkConnectedEvent();
        assert(app.state == kDeviceStateActivating);
        assert(tasks == 1);
        assert(!app.audio_service_.testing);
        assert(app.audio_service_.queued == 0);
    }

    // A reconnect in normal use changes nothing.
    {
        Application app;
        app.state = kDeviceStateIdle;
        app.audio_service_.queued = 3;
        tasks = 0;
        app.HandleNetworkConnectedEvent();
        assert(app.state == kDeviceStateIdle);
        assert(tasks == 0);
        assert(app.audio_service_.queued == 3);
    }
}
'''


class NetworkConnectedTests(unittest.TestCase):
    def test_activation_starts(self):
        compiler = shlex.split(os.environ.get("CXX", "c++"))
        if not compiler or shutil.which(compiler[0]) is None:
            self.skipTest("requires a host C++ compiler")
        application = (ROOT / "main/application.cc").read_text(encoding="utf-8")
        machine = (ROOT / "main/device_state_machine.cc").read_text(encoding="utf-8")
        code = (
            PLATFORM
            + definition(machine, "bool DeviceStateMachine::IsValidTransition(")
            + definition(application, "void Application::HandleNetworkConnectedEvent(")
            + CHECKS
        )
        with tempfile.TemporaryDirectory() as directory:
            source = Path(directory) / "network_connected.cc"
            source.write_text(code, encoding="utf-8")
            executable = Path(directory) / "network_connected"
            compiled = subprocess.run(
                compiler + ["-std=c++17", str(source), "-o", str(executable)],
                capture_output=True,
                text=True,
            )
            self.assertEqual(compiled.returncode, 0, compiled.stdout + compiled.stderr)
            result = subprocess.run([str(executable)], capture_output=True, text=True)
            self.assertEqual(result.returncode, 0, result.stdout + result.stderr)


if __name__ == "__main__":
    unittest.main()
