#pragma once

#include "imguiWindow.hpp"
#include "infoExchange.hpp"

class controls : public imguiWindow{
private:
    [[maybe_unused]] infoExchange* channel;
    bool m_collapsed = false;
    float m_width = 0.f;
public:
    controls(infoExchange* info) : channel(info) {}
    void draw() override;
};