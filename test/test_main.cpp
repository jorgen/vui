#define DOCTEST_CONFIG_IMPLEMENT_WITH_MAIN
#include <doctest/doctest.h>

#include <string>

#include "ui_renderer.h"

namespace
{
// Every frame of every test checks what the toolkit keeps of which component mounts which (G115).
// A frame is always stepped from inside a test, on its thread, so a fault fails that test.
const bool walk_checked = []
{
  vui::ui::detail::set_walk_check([](const std::string &what) { FAIL_CHECK("the toolkit's record of what is mounted: " << what); });
  return true;
}();
} // namespace
