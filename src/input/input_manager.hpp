#pragma once

#include "core/config.hpp"
#include "input/rumble_limiter.hpp"

#include <SDL3/SDL.h>
#include <array>
#include <cstdint>
#include <memory>
#include <optional>
#include <string>
#include <vector>

namespace fzgx {

enum GcButtonBits : uint16_t {
    kGcBtnLeft  = 0x0001,
    kGcBtnRight = 0x0002,
    kGcBtnDown  = 0x0004,
    kGcBtnUp    = 0x0008,
    kGcBtnZ     = 0x0010,
    kGcBtnR     = 0x0020,
    kGcBtnL     = 0x0040,
    kGcBtnA     = 0x0100,
    kGcBtnB     = 0x0200,
    kGcBtnX     = 0x0400,
    kGcBtnY     = 0x0800,
    kGcBtnStart = 0x1000,
};

struct PadState {
    bool connected{false};
    std::string device_label{"Disconnected"};
    uint16_t buttons{0};
    int8_t stick_x{0};     // -128..127
    int8_t stick_y{0};     // -128..127 (up is positive in GC PADStatus)
    int8_t substick_x{0};  // -128..127
    int8_t substick_y{0};  // -128..127
    uint8_t trigger_l{0};  // 0..255
    uint8_t trigger_r{0};  // 0..255
    float norm_stick_x{0.0f};
    float norm_stick_y{0.0f};
    float norm_substick_x{0.0f};
    float norm_substick_y{0.0f};
    float norm_trigger_l{0.0f};
    float norm_trigger_r{0.0f};
};

constexpr size_t kNumGcButtons = 12;
constexpr int kButtonMapDefault = -1;
constexpr int kButtonMapUnbound = -2;

// Pure helper for stick radial deadzone/outer gate, response curve, sensitivity,
// and dual-stage L/R trigger calibration.
void shape_stick(float raw_x,
                 float raw_y,
                 float deadzone,
                 float outer_gate,
                 float& out_norm_x,
                 float& out_norm_y,
                 int8_t& out_gc_x,
                 int8_t& out_gc_y,
                 float sensitivity = 1.0f,
                 float response_curve = 1.0f);

void shape_trigger(float raw_val,
                   float analog_deadzone,
                   float digital_threshold,
                   float& out_norm,
                   uint8_t& out_gc_analog,
                   bool& out_digital_click);

const char* gc_button_name(size_t index);
const char* gc_button_action_hint(size_t index);
uint16_t gc_button_bit(size_t index);
SDL_GamepadButton gc_default_sdl_button(size_t index);
SDL_GamepadButton resolve_mapped_sdl_button(const ControllerPortConfig& pc, size_t index);
const char* sdl_gamepad_button_label(SDL_GamepadButton button);

class IInputProvider {
public:
    virtual ~IInputProvider() = default;
    virtual const char* name() const = 0;
    virtual void poll(const AppConfig& config, std::array<PadState, 4>& ports) = 0;
    virtual void set_rumble(int port, float low_freq, float high_freq, uint32_t duration_ms) = 0;
};

class SdlInputProvider final : public IInputProvider {
public:
    SdlInputProvider() = default;
    ~SdlInputProvider() override;

    const char* name() const override { return "SDL3 Gamepad + Keyboard"; }
    void handle_sdl_event(const SDL_Event& ev);
    void refresh_devices();
    void poll(const AppConfig& config, std::array<PadState, 4>& ports) override;
    void set_rumble(int port, float low_freq, float high_freq, uint32_t duration_ms) override;

    std::vector<std::string> connected_device_names() const;
    bool overlay_chord_triggered();

    void begin_button_capture();
    void cancel_button_capture();
    bool is_capturing_button() const { return capturing_button_; }
    std::optional<SDL_GamepadButton> take_captured_button();

private:
    struct OpenPad {
        SDL_JoystickID id{0};
        SDL_Gamepad* handle{nullptr};
        std::string name;
    };
    struct PortRumbleState {
        SDL_JoystickID bound_id{0};
        bool rumble_enabled{true};
        RumbleLimiter limiter{};
    };
    SDL_Gamepad* find_pad_by_id(SDL_JoystickID id) const;
    SDL_Gamepad* resolve_rumble_pad(int port) const;

    std::vector<OpenPad> open_pads_;
    std::array<PortRumbleState, 4> port_rumble_{};
    bool prev_chord_held_{false};
    bool capturing_button_{false};
    std::optional<SDL_GamepadButton> captured_button_{};
};

// Future WUP-028 GameCube USB Adapter provider (libusb) behind IInputProvider.
class GcUsbAdapterProvider final : public IInputProvider {
public:
    const char* name() const override { return "GameCube USB Adapter (WUP-028 Stub)"; }
    void poll(const AppConfig&, std::array<PadState, 4>&) override {}
    void set_rumble(int, float, float, uint32_t) override {}
    bool is_adapter_detected() const { return false; }
};

class InputManager {
public:
    InputManager();

    void handle_sdl_event(const SDL_Event& ev);
    void refresh_devices();
    void poll(const AppConfig& config);
    void test_rumble(int port);
    // Game-driven rumble (PADControlMotor); intensities 0..1, zero stops the motor.
    void set_rumble(int port, float low_freq, float high_freq, uint32_t duration_ms);

    const PadState& port_state(int port) const;
    void set_synthetic_pad(int port, const PadState& state) {
        if (port >= 0 && port < 4) ports_[static_cast<size_t>(port)] = state;
    }
    const std::array<PadState, 4>& all_ports() const { return ports_; }
    std::vector<std::string> connected_device_names() const;
    bool poll_overlay_gamepad_toggle();

    void begin_button_capture();
    void cancel_button_capture();
    bool is_capturing_button() const;
    std::optional<SDL_GamepadButton> take_captured_button();

private:
    std::unique_ptr<SdlInputProvider> sdl_provider_;
    std::unique_ptr<GcUsbAdapterProvider> gc_adapter_provider_;
    std::array<PadState, 4> ports_{};
};

} // namespace fzgx
