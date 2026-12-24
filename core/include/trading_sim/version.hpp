#pragma once

// Nothing under core/include or core/src may depend on Python; only core/bindings does (ADR 0004).
namespace trading_sim {

[[nodiscard]] const char* version() noexcept;

}  // namespace trading_sim
