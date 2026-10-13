#include <settings/registry.h>

#include <base/process.h>

// Apart from registry.cpp because it reads what libbase recorded at startup, which the host build
// of this library has no copy of.
namespace desktop::settings::domain {

std::unique_ptr<Store> openApplication(Diagnostic &error, const Roots &roots) {
  return openProgram(roots, base::programPath(), error);
}

} // namespace desktop::settings::domain
