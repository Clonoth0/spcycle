#include <memory>

// Visible to the runtime oracle, opaque to the single-TU analyzer.
void hold_external(std::shared_ptr<void> owner) {
    static std::shared_ptr<void> held;
    held = owner;
}
