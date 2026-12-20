#include "core/InputSystem.h"

#include <GLFW/glfw3.h>

#include <algorithm>
#include <fstream>
#include <sstream>
#include <utility>

namespace {
int keyFromName(const std::string& name) {
    if (name.size() == 1) {
        const unsigned char c = static_cast<unsigned char>(name[0]);
        if (c >= 'A' && c <= 'Z') return GLFW_KEY_A + (c - 'A');
        if (c >= '0' && c <= '9') return GLFW_KEY_0 + (c - '0');
    }
    if (name == "SPACE") return GLFW_KEY_SPACE;
    if (name == "ESCAPE") return GLFW_KEY_ESCAPE;
    if (name == "ENTER") return GLFW_KEY_ENTER;
    if (name == "TAB") return GLFW_KEY_TAB;
    if (name == "SHIFT") return GLFW_KEY_LEFT_SHIFT;
    if (name == "CTRL") return GLFW_KEY_LEFT_CONTROL;
    if (name == "ALT") return GLFW_KEY_LEFT_ALT;
    if (name == "UP") return GLFW_KEY_UP;
    if (name == "DOWN") return GLFW_KEY_DOWN;
    if (name == "LEFT") return GLFW_KEY_LEFT;
    if (name == "RIGHT") return GLFW_KEY_RIGHT;
    if (name.size() >= 2 && name[0] == 'F') {
        try {
            const int number = std::stoi(name.substr(1));
            if (number >= 1 && number <= 25) return GLFW_KEY_F1 + number - 1;
        } catch (...) {}
    }
    return -1;
}
}

bool InputState::isKeyDown(int key) const noexcept {
    return key >= 0 && static_cast<std::size_t>(key) < keys_.size() && keys_[key] != 0;
}
bool InputState::wasKeyPressed(int key) const noexcept {
    return key >= 0 && static_cast<std::size_t>(key) < pressed_.size() && pressed_[key] != 0;
}
bool InputState::wasKeyReleased(int key) const noexcept {
    return key >= 0 && static_cast<std::size_t>(key) < released_.size() && released_[key] != 0;
}
bool InputState::isMouseButtonDown(int button) const noexcept {
    return button >= 0 && static_cast<std::size_t>(button) < mouse_.size() && mouse_[button] != 0;
}
bool InputState::wasMouseButtonPressed(int button) const noexcept {
    return button >= 0 && static_cast<std::size_t>(button) < mousePressed_.size() && mousePressed_[button] != 0;
}
bool InputState::wasMouseButtonReleased(int button) const noexcept {
    return button >= 0 && static_cast<std::size_t>(button) < mouseReleased_.size() && mouseReleased_[button] != 0;
}
double InputState::actionValue(std::string_view action) const noexcept {
    const auto found = actions_.find(std::string(action));
    return found == actions_.end() ? 0.0 : found->second;
}

InputSystem::InputSystem() {
    state_.events_.reserve(256);
    bindAction("MoveForward", GLFW_KEY_W, GLFW_KEY_S);
    bindAction("MoveRight", GLFW_KEY_D, GLFW_KEY_A);
    bindAction("MoveUp", GLFW_KEY_SPACE, GLFW_KEY_LEFT_CONTROL);
    bindAction("Pause", GLFW_KEY_ESCAPE);
    bindAction("Interact", GLFW_KEY_E);
}
InputSystem::~InputSystem() { detach(); }

void InputSystem::attach(GLFWwindow* window) {
    if (window_ == window) return;
    detach();
    if (!window) return;
    window_ = window;
    previousUserPointer_ = glfwGetWindowUserPointer(window_);
    glfwSetWindowUserPointer(window_, this);
    glfwSetKeyCallback(window_, keyCallback);
    glfwSetCharCallback(window_, charCallback);
    glfwSetMouseButtonCallback(window_, mouseButtonCallback);
    glfwSetCursorPosCallback(window_, cursorCallback);
    glfwSetScrollCallback(window_, scrollCallback);
    glfwSetWindowFocusCallback(window_, focusCallback);
}
void InputSystem::detach() {
    if (!window_) return;
    // Do not overwrite callbacks installed by another owner after attach().
    glfwSetKeyCallback(window_, nullptr);
    glfwSetCharCallback(window_, nullptr);
    glfwSetMouseButtonCallback(window_, nullptr);
    glfwSetCursorPosCallback(window_, nullptr);
    glfwSetScrollCallback(window_, nullptr);
    glfwSetWindowFocusCallback(window_, nullptr);
    glfwSetWindowUserPointer(window_, previousUserPointer_);
    window_ = nullptr;
    previousUserPointer_ = nullptr;
}
void InputSystem::beginFrame() {
    state_.pressed_.fill(0);
    state_.released_.fill(0);
    state_.mousePressed_.fill(0);
    state_.mouseReleased_.fill(0);
    state_.events_.clear();
}
void InputSystem::bindAction(std::string name, int positiveKey, int negativeKey) {
    bindings_.insert_or_assign(std::move(name), ActionBinding{positiveKey, negativeKey});
}
bool InputSystem::loadBindings(const std::string& path, std::string* error) {
    std::ifstream input(path);
    if (!input) {
        if (error) *error = "Input binding file not found: " + path;
        return false;
    }
    std::string line;
    std::size_t lineNumber = 0;
    while (std::getline(input, line)) {
        ++lineNumber;
        const auto comment = line.find('#');
        if (comment != std::string::npos) line.erase(comment);
        std::istringstream parser(line);
        std::string action, positive, negative, extra;
        if (!(parser >> action)) continue;
        if (!(parser >> positive)) {
            if (error) *error = "Missing positive key at line " + std::to_string(lineNumber);
            return false;
        }
        parser >> negative;
        if (parser >> extra) {
            if (error) *error = "Too many tokens at line " + std::to_string(lineNumber);
            return false;
        }
        const int positiveCode = keyFromName(positive);
        const int negativeCode = negative.empty() ? -1 : keyFromName(negative);
        if (positiveCode < 0 || (!negative.empty() && negativeCode < 0)) {
            if (error) *error = "Unknown key at line " + std::to_string(lineNumber);
            return false;
        }
        bindAction(action, positiveCode, negativeCode);
    }
    return true;
}

InputSystem* InputSystem::from(GLFWwindow* window) noexcept {
    return window ? static_cast<InputSystem*>(glfwGetWindowUserPointer(window)) : nullptr;
}
void InputSystem::appendEvent(const InputEvent& event) {
    constexpr std::size_t MaxEventsPerFrame = 4096;
    if (state_.events_.size() < MaxEventsPerFrame) state_.events_.push_back(event);
}
void InputSystem::onKey(int key, int action, int modifiers) {
    if (key < 0 || static_cast<std::size_t>(key) >= state_.keys_.size()) return;
    if (action == GLFW_PRESS || action == GLFW_REPEAT) {
        if (action == GLFW_PRESS && state_.keys_[key] == 0) state_.pressed_[key] = 1;
        state_.keys_[key] = 1;
        appendEvent({InputEventType::KeyDown, key, 0, 0.0, 0.0, modifiers});
    } else if (action == GLFW_RELEASE) {
        if (state_.keys_[key] != 0) state_.released_[key] = 1;
        state_.keys_[key] = 0;
        appendEvent({InputEventType::KeyUp, key, 0, 0.0, 0.0, modifiers});
    }
    for (const auto& entry : bindings_) {
        const auto& binding = entry.second;
        state_.actions_[entry.first] =
            (binding.positive >= 0 && state_.isKeyDown(binding.positive) ? 1.0 : 0.0) -
            (binding.negative >= 0 && state_.isKeyDown(binding.negative) ? 1.0 : 0.0);
    }
}
void InputSystem::onChar(unsigned int codepoint) {
    appendEvent({InputEventType::Text, 0, codepoint});
}
void InputSystem::onMouseButton(int button, int action, int modifiers) {
    if (button < 0 || static_cast<std::size_t>(button) >= state_.mouse_.size()) return;
    if (action == GLFW_PRESS) {
        if (state_.mouse_[button] == 0) state_.mousePressed_[button] = 1;
        state_.mouse_[button] = 1;
        appendEvent({InputEventType::MouseButtonDown, button, 0, 0.0, 0.0, modifiers});
    } else if (action == GLFW_RELEASE) {
        if (state_.mouse_[button] != 0) state_.mouseReleased_[button] = 1;
        state_.mouse_[button] = 0;
        appendEvent({InputEventType::MouseButtonUp, button, 0, 0.0, 0.0, modifiers});
    }
}
void InputSystem::onFocus(bool focused) {
    if (focused) return;
    for (std::size_t key = 0; key < state_.keys_.size(); ++key) {
        if (state_.keys_[key]) state_.released_[key] = 1;
        state_.keys_[key] = 0;
    }
    for (std::size_t button = 0; button < state_.mouse_.size(); ++button) {
        if (state_.mouse_[button]) state_.mouseReleased_[button] = 1;
        state_.mouse_[button] = 0;
    }
    for (auto& action : state_.actions_) action.second = 0.0;
    appendEvent({InputEventType::FocusLost});
}
void InputSystem::keyCallback(GLFWwindow* w, int key, int, int action, int mods) {
    if (auto* self = from(w)) self->onKey(key, action, mods);
}
void InputSystem::charCallback(GLFWwindow* w, unsigned int cp) {
    if (auto* self = from(w)) self->onChar(cp);
}
void InputSystem::mouseButtonCallback(GLFWwindow* w, int button, int action, int mods) {
    if (auto* self = from(w)) self->onMouseButton(button, action, mods);
}
void InputSystem::cursorCallback(GLFWwindow* w, double x, double y) {
    if (auto* self = from(w)) {
        self->appendEvent({InputEventType::MouseMove, 0, 0, x, y});
        if (self->pointerHandler_) self->pointerHandler_(x, y);
    }
}
void InputSystem::scrollCallback(GLFWwindow* w, double x, double y) {
    if (auto* self = from(w)) {
        self->appendEvent({InputEventType::MouseScroll, 0, 0, x, y});
        if (self->scrollHandler_) self->scrollHandler_(x, y);
    }
}
void InputSystem::focusCallback(GLFWwindow* w, int focused) {
    if (auto* self = from(w)) self->onFocus(focused == GLFW_TRUE);
}
