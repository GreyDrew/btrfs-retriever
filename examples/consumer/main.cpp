#include <bfr/gui_api.hpp>
#include <iostream>
int main(int argc, char** argv) {
    bfr::gui::GuiApi api;
    auto r = api.open_image(argc > 1 ? argv[1] : "/nonexistent");
    std::cout << (std::holds_alternative<bfr::gui::ImageInfo>(r) ? "opened" : "open failed (expected for a missing file)") << "\n";
}
