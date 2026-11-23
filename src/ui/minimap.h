#pragma once

#include "core/timer_manager.h"
#include "render/core/color.h"
#include "render/core/texture_handle.h"
#include "render/scene/input_area.h"
#include "render/scene/node.h"
#include "syntax/token_style.h"
#include "text/buffer.h"
#include "text/operations.h"

#include <array>
#include <cstddef>
#include <cstdint>
#include <functional>
#include <optional>
#include <unordered_map>
#include <vector>

class Box;
class ImageNode;

namespace plume {
  // The text drawn very small beside the view: one pixel per character, one row per line of the
  // file (never wrapped). The part in view is marked; pressing elsewhere goes there, dragging
  // scrolls. A text taller than the view scrolls past in step, so only what shows is ever drawn.
  class Minimap final : public Node {
  public:
    using Colors = std::array<Color, static_cast<std::size_t>(TokenStyle::Count)>;
    struct Frame {
      const Buffer& buffer;
      SyntaxSource* syntax = nullptr;
      const Colors& colors;
      int tabWidth = 8;
      // All in lines of the text, fractions included: what is above the view, what is in it, and
      // the furthest it scrolls.
      double top = 0.0;
      double shown = 0.0;
      double last = 0.0;
      const std::vector<Match>& matches;
      std::optional<std::size_t> currentMatch;
    };

    Minimap();
    ~Minimap() override;

    void update(Renderer& renderer, const Frame& frame);
    // Forgets what was drawn: another text, other colors.
    void invalidate();
    // Search hits changed.
    void matchesChanged() noexcept { ++m_overlay; }

    // Asked to put this line (a fraction included) at the top of the view.
    void setOnScroll(std::function<void(double)> callback) { m_onScroll = std::move(callback); }
    void setOnWheel(std::function<bool(const InputArea::PointerData&)> callback) { m_onWheel = std::move(callback); }
    // Wants update() again although nothing the owner knows of changed.
    void setOnRefresh(std::function<void()> callback) { m_onRefresh = std::move(callback); }
    InputArea* inputArea() const noexcept { return m_area; }

    // Where things are, in pixels of the node and lines of the text.
    struct Geometry {
      double lineHeight = 2.0;
      // Pixels of the drawn text above the node.
      double offset = 0.0;
      double sliderTop = 0.0;
      double sliderHeight = 0.0;
      // Lines scrolled per pixel the slider moves.
      double linesPerPixel = 0.0;
    };
    static Geometry geometry(double height, double lineHeight, std::size_t lines, double top, double shown, double last);

  private:
    static constexpr std::size_t kChunkLines = 64;

    void doInvalidateGpuResources(Renderer& renderer) override;
    void doRebindRenderer(Renderer& renderer) override { m_renderer = &renderer; }
    void press(const InputArea::PointerData& data);
    void motion(const InputArea::PointerData& data);
    void updateSlider();
    const std::vector<std::uint32_t>& chunk(const Frame& frame, std::size_t index);
    void compose(const Frame& frame, std::int64_t offset);

    ImageNode* m_image = nullptr;
    Box* m_edge = nullptr;
    Box* m_slider = nullptr;
    InputArea* m_area = nullptr;
    Renderer* m_renderer = nullptr;
    TextureHandle m_texture;

    // In device pixels.
    int m_width = 0;
    int m_height = 0;
    int m_charWidth = 1;
    int m_lineHeight = 2;
    int m_tabWidth = 8;

    // Drawn lines by the chunk they are in; a chunk is kChunkLines rows of m_lineHeight pixels.
    std::unordered_map<std::size_t, std::vector<std::uint32_t>> m_chunks;
    std::vector<std::uint32_t> m_pixels;
    std::size_t m_bufferRevision = 0;
    std::uint64_t m_syntaxRevision = 0;
    const SyntaxSource* m_syntax = nullptr;
    // What the texture shows, to tell when it is still right.
    std::int64_t m_offset = -1;
    std::uint64_t m_content = 0;
    std::uint64_t m_overlay = 0;
    std::uint64_t m_shownContent = 0;
    std::uint64_t m_shownOverlay = 0;

    Geometry m_geometry;
    double m_top = 0.0;
    double m_shown = 0.0;
    double m_last = 0.0;
    bool m_dragging = false;
    float m_dragY = 0.0F;
    double m_dragTop = 0.0;

    Timer m_refresh;
    std::function<void(double)> m_onScroll;
    std::function<bool(const InputArea::PointerData&)> m_onWheel;
    std::function<void()> m_onRefresh;
  };
} // namespace plume
