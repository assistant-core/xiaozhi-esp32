#pragma once

enum DeviceState {
    kDeviceStateIdle,
    kDeviceStateListening,
    kDeviceStateSpeaking,
    kDeviceStateConnecting,
};

struct Application {
    DeviceState state = kDeviceStateIdle;
    static Application& GetInstance() {
        static Application app;
        return app;
    }
    DeviceState GetDeviceState() { return state; }
    void DismissAlert() {}
};
