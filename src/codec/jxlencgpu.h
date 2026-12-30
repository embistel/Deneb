#pragma once
// JPEG XL saved with the graphics card's help: a lossy image's search for each block's transform, the larger part of
// libjxl's work at Deneb's setting. Deneb's libjxl asks for what every transform costs at every place (jxl/deneb_hooks.h);
// the card works that out (shaders/jxl_acs_cs.hlsl) and libjxl chooses among them as it does among its own.
#include <memory>

namespace deneb::jxlencgpu {

// Has the card made ready on a thread of its own, for a job about to come (never at Deneb's start: half a second).
void Start();
// After a job: lets go of the card, and of the memory held for it.
void Stop();

// While it lives, the lossy encodes of the thread that made it have the card do the search, when it is ready; else, and
// when something fails there, libjxl does it.
class Search {
public:
    Search();
    ~Search();
    Search(const Search&) = delete;
    Search& operator=(const Search&) = delete;
private:
    struct State;
    std::unique_ptr<State> s_;
};

} // namespace deneb::jxlencgpu
