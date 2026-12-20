#pragma once

#include <array>
#include <cstdint>
#include <functional>
#include <string>
#include <string_view>
#include <unordered_map>
#include <vector>

struct GLFWwindow;

enum class InputEventType : std::uint8_t {
    KeyDown, KeyUp, Text, MouseButtonDown, MouseButtonUp,
    MouseMove, MouseScroll, FocusLost
};

struct InputEvent {
    InputEventType type = InputEventType::KeyDown;
    int code = 0;
    unsigned int character = 0;
    double x = 0.0;
    double y = 0.0;
    int modifiers = 0;
};

class InputState {
public:
    bool isKeyDown(int key) const noexcept;
    bool wasKeyPressed(int key) const noexcept;
    bool wasKeyReleased(int key) const noexcept;
    bool isMouseButtonDown(int button) const noexcept;
    bool wasMouseButtonPressed(int button) const noexcept;
    bool wasMouseButtonReleased(int button) const noexcept;
    double actionValue(std::string_view action) const noexcept;
    const std::vector<InputEvent>& events() const noexcept { return events_; }

private:
    friend class InputSystem;
    static constexpr std::size_t KeyCapacity = 512;
    static constexpr std::size_t MouseCapacity = 16;
    std::array<std::uint8_t, KeyCapacity> keys_{};
    std::array<std::uint8_t, KeyCapacity> pressed_{};
    std::array<std::uint8_t, KeyCapacity> released_{};
    std::array<std::uint8_t, MouseCapacity> mouse_{};
    std::array<std::uint8_t, MouseCapacity> mousePressed_{};
    std::array<std::uint8_t, MouseCapacity> mouseReleased_{};
    std::unordered_map<std::string, double> actions_;
    std::vector<InputEvent> events_;
};

class InputSystem {
public:
    using PointerHandler = std::function<void(double, double)>;
    using ScrollHandler = std::function<void(double, double)>;

    InputSystem();
    ~InputSystem();
    InputSystem(const InputSystem&) = delete;
    InputSystem& operator=(const InputSystem&) = delete;

    void attach(GLFWwindow* window);
    void detach();
    void beginFrame();
    const InputState& state() const noexcept { return state_; }

    void bindAction(std::string name, int positiveKey, int negativeKey = -1);
    bool loadBindings(const std::string& path, std::string* error = nullptr);
    void setPointerHandler(PointerHandler handler) { pointerHandler_ = std::move(handler); }
    void setScrollHandler(ScrollHandler handler) { scrollHandler_ = std::move(handler); }

private:
    struct ActionBinding { int positive = -1; int negative = -1; };

    static InputSystem* from(GLFWwindow* window) noexcept;
    static void keyCallback(GLFWwindow*, int, int, int, int);
    static void charCallback(GLFWwindow*, unsigned int);
    static void mouseButtonCallback(GLFWwindow*, int, int, int);
    static void cursorCallback(GLFWwindow*, double, double);
    static void scrollCallback(GLFWwindow*, double, double);
    static void focusCallback(GLFWwindow*, int);

    void onKey(int key, int action, int modifiers);
    void onChar(unsigned int codepoint);
    void onMouseButton(int button, int action, int modifiers);
    void onFocus(bool focused);
    void appendEvent(const InputEvent& event);

    GLFWwindow* window_ = nullptr;
    void* previousUserPointer_ = nullptr;
    PointerHandler pointerHandler_;
    ScrollHandler scrollHandler_;
    InputState state_;
    std::unordered_map<std::string, ActionBinding> bindings_;
};
