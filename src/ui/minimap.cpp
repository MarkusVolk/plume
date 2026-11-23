#include "ui/minimap.h"

#include "render/core/renderer.h"
#include "render/core/texture_manager.h"
#include "render/scene/image_node.h"
#include "ui/controls/box.h"
#include "ui/palette.h"

#include <algorithm>
#include <chrono>
#include <cmath>
#include <glib.h>
#include <linux/input-event-codes.h>
#include <memory>
#include <string>
#include <utility>

namespace {
  constexpr float kPadding = 4.0F;
  // Edits show here a moment later, so typing never waits for it.
  constexpr auto kRefreshDelay = std::chrono::milliseconds(120);
  // Chunks with more text than this (very long lines) are drawn without colors.
  constexpr std::size_t kMaxStyledBytes = 128U * 1024U;
  constexpr std::size_t kMaxChunks = 64;

  std::uint32_t pack(const Color& color, float alpha) {
    const auto channel = [](float value) {
      return static_cast<std::uint32_t>(std::lround(std::clamp(value, 0.0F, 1.0F) * 255.0F));
    };
    const std::array<std::uint8_t, 4> bytes{
        static_cast<std::uint8_t>(channel(color.r)), static_cast<std::uint8_t>(channel(color.g)),
        static_cast<std::uint8_t>(channel(color.b)), static_cast<std::uint8_t>(channel(color.a * alpha))
    };
    std::uint32_t pixel = 0;
    std::copy(bytes.begin(), bytes.end(), reinterpret_cast<std::uint8_t*>(&pixel));
    return pixel;
  }

  // How much ink a character has in the upper and the lower half of its cell.
  std::pair<float, float> ink(gunichar character) {
    switch (character) {
    case '.':
    case ',':
    case '_':
      return {0.0F, 0.35F};
    case '\'':
    case '"':
    case '`':
    case '^':
      return {0.4F, 0.0F};
    case '-':
    case '~':
    case '=':
    case ':':
    case ';':
    case '+':
      return {0.3F, 0.3F};
    default:
      break;
    }
    if (character < 0x80 && g_ascii_islower(static_cast<gchar>(character))) {
      const bool ascends = character == 'b' || character == 'd' || character == 'f' || character == 'h'
          || character == 'k' || character == 'l' || character == 't';
      return {ascends ? 0.6F : 0.4F, 0.6F};
    }
    return {0.65F, 0.65F};
  }
} // namespace

plume::Minimap::Minimap() {
  setClipChildren(true);
  auto image = std::make_unique<ImageNode>();
  m_image = static_cast<ImageNode*>(addChild(std::move(image)));
  auto edge = std::make_unique<Box>();
  edge->setFill(colorSpecFromRole(ColorRole::OutlineVariant, 0.5F));
  m_edge = static_cast<Box*>(addChild(std::move(edge)));
  auto slider = std::make_unique<Box>();
  slider->setZIndex(1);
  m_slider = static_cast<Box*>(addChild(std::move(slider)));

  auto area = std::make_unique<InputArea>();
  area->setAcceptedButtons(InputArea::buttonMask({BTN_LEFT}));
  area->setOnPress([this](const InputArea::PointerData& data) { press(data); });
  area->setOnMotion([this](const InputArea::PointerData& data) { motion(data); });
  area->setOnEnter([this](const InputArea::PointerData&) { updateSlider(); });
  area->setOnLeave([this] { updateSlider(); });
  area->setOnAxisHandler([this](const InputArea::PointerData& data) { return m_onWheel && m_onWheel(data); });
  area->setZIndex(2);
  m_area = static_cast<InputArea*>(addChild(std::move(area)));
  updateSlider();
}

plume::Minimap::~Minimap() {
  if (m_texture.valid() && m_renderer) {
    m_renderer->textureManager().unload(m_texture);
  }
}

void plume::Minimap::doInvalidateGpuResources(Renderer& renderer) {
  m_renderer = &renderer;
  if (m_texture.valid()) {
    renderer.textureManager().unload(m_texture);
  }
  m_texture = {};
  m_image->setTextureId({});
  m_offset = -1;
  markLayoutDirty();
}

void plume::Minimap::invalidate() {
  m_chunks.clear();
  m_refresh.stop();
  ++m_content;
}

plume::Minimap::Geometry plume::Minimap::geometry(
    double height, double lineHeight, std::size_t lines, double top, double shown, double last
) {
  Geometry result{.lineHeight = lineHeight};
  // The view scrolls a little past the end; the slider needs that room as well.
  const double total = std::max(static_cast<double>(lines), last + shown) * lineHeight;
  const double overflow = std::max(0.0, total - height);
  const double progress = last > 0.0 ? std::clamp(top / last, 0.0, 1.0) : 0.0;
  result.offset = progress * overflow;
  result.sliderHeight = std::min(height, shown * lineHeight);
  result.sliderTop = top * lineHeight - result.offset;
  // From the first position of the slider to its last one, the whole text goes by.
  const double travel = last * lineHeight - overflow;
  result.linesPerPixel = travel > 0.0 ? last / travel : 0.0;
  return result;
}

void plume::Minimap::update(Renderer& renderer, const Frame& frame) {
  m_renderer = &renderer;
  const float scale = std::max(1.0F, renderer.renderScale());
  const int deviceWidth = std::max(1, static_cast<int>(std::lround(width() * scale)));
  const int deviceHeight = std::max(1, static_cast<int>(std::lround(height() * scale)));
  const int charWidth = std::max(1, static_cast<int>(std::lround(scale)));
  const int lineHeight = std::max(2, static_cast<int>(std::lround(2.0F * scale)));
  if (deviceWidth != m_width || charWidth != m_charWidth || lineHeight != m_lineHeight || frame.tabWidth != m_tabWidth) {
    invalidate();
  }
  if (deviceWidth != m_width || deviceHeight != m_height) {
    m_offset = -1;
  }
  m_width = deviceWidth;
  m_height = deviceHeight;
  m_charWidth = charWidth;
  m_lineHeight = lineHeight;
  m_tabWidth = frame.tabWidth;

  if (frame.syntax != m_syntax) {
    m_syntax = frame.syntax;
    invalidate();
  }
  const std::uint64_t syntaxRevision = frame.syntax ? frame.syntax->revision() : 0;
  if (frame.buffer.revision() != m_bufferRevision || syntaxRevision != m_syntaxRevision) {
    // An edit: the old picture stays until the refresh, however many more follow.
    if (!m_chunks.empty() && !m_refresh.active()) {
      m_refresh.start(kRefreshDelay, [this] {
        invalidate();
        if (m_onRefresh) {
          m_onRefresh();
        }
      });
    }
    m_bufferRevision = frame.buffer.revision();
    m_syntaxRevision = syntaxRevision;
  }

  m_top = frame.top;
  m_shown = frame.shown;
  m_last = frame.last;
  m_geometry = geometry(
      height(), static_cast<double>(lineHeight) / scale, frame.buffer.lineCount(), m_top, m_shown, m_last
  );
  const auto offset = static_cast<std::int64_t>(std::llround(m_geometry.offset * scale));
  if (offset != m_offset || m_content != m_shownContent || m_overlay != m_shownOverlay) {
    compose(frame, offset);
    auto& textures = renderer.textureManager();
    const auto* bytes = reinterpret_cast<const std::uint8_t*>(m_pixels.data());
    if (m_texture.width != m_width || m_texture.height != m_height
        || !textures.updateSubImage(m_texture, bytes, 0, 0, m_width, m_height, TextureDataFormat::Rgba)) {
      textures.replace(m_texture, bytes, m_width, m_height, TextureDataFormat::Rgba);
    }
    m_image->setTextureId(m_texture.id);
    m_image->setTextureSize(m_width, m_height);
    m_image->markPaintDirty();
    m_offset = offset;
    m_shownContent = m_content;
    m_shownOverlay = m_overlay;
  }

  m_image->setPosition(0.0F, 0.0F);
  m_image->setFrameSize(static_cast<float>(m_width) / scale, static_cast<float>(m_height) / scale);
  m_edge->setPosition(0.0F, 0.0F);
  m_edge->setSize(1.0F, height());
  m_area->setPosition(0.0F, 0.0F);
  m_area->setFrameSize(width(), height());
  updateSlider();
}

void plume::Minimap::updateSlider() {
  m_slider->setVisible(m_last > 0.0);
  m_slider->setFill(colorSpecFromRole(ColorRole::OnSurface, m_dragging ? 0.2F : m_area->hovered() ? 0.14F : 0.08F));
  m_slider->setPosition(1.0F, static_cast<float>(m_geometry.sliderTop));
  m_slider->setSize(std::max(0.0F, width() - 1.0F), static_cast<float>(m_geometry.sliderHeight));
}

// One pixel row of lines, drawn the way the text reads: indentation, words and their colors.
const std::vector<std::uint32_t>& plume::Minimap::chunk(const Frame& frame, std::size_t index) {
  if (const auto found = m_chunks.find(index); found != m_chunks.end()) {
    return found->second;
  }
  if (m_chunks.size() >= kMaxChunks) {
    m_chunks.clear();
  }
  const Buffer& buffer = frame.buffer;
  const std::uint32_t blank = pack(frame.colors[0], 0.0F);
  std::vector<std::uint32_t> pixels(
      kChunkLines * static_cast<std::size_t>(m_lineHeight) * static_cast<std::size_t>(m_width), blank
  );
  const std::size_t first = index * kChunkLines;
  const std::size_t end = std::min(first + kChunkLines, buffer.lineCount());
  const std::size_t columns = static_cast<std::size_t>(m_width / m_charWidth);
  const std::size_t padding = static_cast<std::size_t>(kPadding);
  std::vector<TokenStyle> styles;
  const std::size_t begin = first < end ? buffer.lineStart(first) : 0;
  if (frame.syntax && first < end) {
    const std::size_t stop = buffer.lineEnd(end - 1);
    if (stop - begin <= kMaxStyledBytes) {
      frame.syntax->styles(begin, stop, styles);
    }
  }
  // Ink of the rows of a line: an upper part, a lower one, and at higher scales a gap below.
  const int gap = m_lineHeight >= 3 ? std::max(1, m_lineHeight / 4) : 0;
  const int upper = (m_lineHeight - gap) / 2;
  for (std::size_t line = first; line < end; ++line) {
    const std::size_t start = buffer.lineStart(line);
    const std::string text = buffer.text(start, std::min(buffer.lineLength(line), columns * 4));
    std::uint32_t* row = pixels.data() + (line - first) * static_cast<std::size_t>(m_lineHeight * m_width);
    std::size_t column = 0;
    for (std::size_t at = 0; at < text.size() && column + padding < columns;) {
      if (text[at] == '\t') {
        const auto tab = static_cast<std::size_t>(std::max(1, m_tabWidth));
        column += tab - column % tab;
        ++at;
        continue;
      }
      const gunichar character =
          g_utf8_get_char_validated(text.data() + at, static_cast<gssize>(text.size() - at));
      if (character == static_cast<gunichar>(-1) || character == static_cast<gunichar>(-2)) {
        ++at;
        continue;
      }
      const std::size_t offset = start + at - begin;
      at = static_cast<std::size_t>(g_utf8_next_char(text.data() + at) - text.data());
      if (g_unichar_iszerowidth(character)) {
        continue;
      }
      const std::size_t cells = g_unichar_iswide(character) ? 2 : 1;
      if (!g_unichar_isspace(character)) {
        const TokenStyle style = offset < styles.size() ? styles[offset] : TokenStyle::None;
        const Color& color = frame.colors[static_cast<std::size_t>(style)];
        const auto [top, bottom] = ink(character);
        const std::uint32_t topPixel = pack(color, top), bottomPixel = pack(color, bottom);
        const std::size_t left = (column + padding) * static_cast<std::size_t>(m_charWidth);
        const std::size_t right =
            std::min(left + cells * static_cast<std::size_t>(m_charWidth), static_cast<std::size_t>(m_width));
        for (int y = 0; y < m_lineHeight - gap; ++y) {
          std::uint32_t* out = row + static_cast<std::size_t>(y) * static_cast<std::size_t>(m_width);
          std::fill(out + left, out + right, y < upper ? topPixel : bottomPixel);
        }
      }
      column += cells;
    }
  }
  return m_chunks.emplace(index, std::move(pixels)).first->second;
}

void plume::Minimap::compose(const Frame& frame, std::int64_t offset) {
  const auto stride = static_cast<std::size_t>(m_width);
  m_pixels.assign(stride * static_cast<std::size_t>(m_height), pack(frame.colors[0], 0.0F));
  const std::int64_t chunkRows = static_cast<std::int64_t>(kChunkLines) * m_lineHeight;
  const std::int64_t contentRows = static_cast<std::int64_t>(frame.buffer.lineCount()) * m_lineHeight;
  for (std::int64_t y = 0; y < m_height && offset + y < contentRows;) {
    const std::int64_t source = offset + y;
    const std::int64_t within = source % chunkRows;
    const std::int64_t rows = std::min({chunkRows - within, static_cast<std::int64_t>(m_height) - y, contentRows - source});
    const auto& pixels = chunk(frame, static_cast<std::size_t>(source / chunkRows));
    const auto from = pixels.begin() + within * m_width;
    std::copy(from, from + rows * m_width, m_pixels.begin() + y * m_width);
    y += rows;
  }

  // Search hits: the line is marked across, the current one more strongly.
  if (frame.matches.empty()) {
    return;
  }
  const Buffer& buffer = frame.buffer;
  const auto firstLine = static_cast<std::size_t>(offset / m_lineHeight);
  const auto lastLine = std::min(
      static_cast<std::size_t>((offset + m_height) / m_lineHeight), buffer.lineCount() - 1
  );
  if (firstLine > lastLine) {
    return;
  }
  const std::size_t from = buffer.lineStart(firstLine), to = buffer.lineEnd(lastLine);
  const Color hit = colorForRole(ColorRole::Secondary), current = colorForRole(ColorRole::Primary);
  auto at = std::lower_bound(
      frame.matches.begin(), frame.matches.end(), from, [](const Match& match, std::size_t value) { return match.offset < value; }
  );
  for (; at != frame.matches.end() && at->offset <= to; ++at) {
    const bool isCurrent =
        frame.currentMatch && static_cast<std::size_t>(at - frame.matches.begin()) == *frame.currentMatch;
    const std::uint32_t pixel = pack(isCurrent ? current : hit, isCurrent ? 1.0F : 0.3F);
    const std::int64_t top = static_cast<std::int64_t>(buffer.lineOf(at->offset)) * m_lineHeight - offset;
    for (std::int64_t y = std::max<std::int64_t>(top, 0); y < std::min<std::int64_t>(top + m_lineHeight, m_height); ++y) {
      std::uint32_t* row = m_pixels.data() + static_cast<std::size_t>(y) * stride;
      for (std::size_t x = 0; x < stride; ++x) {
        // Text stays readable on a marked line; the current hit covers it.
        if (isCurrent || row[x] >> 24U == 0U) {
          row[x] = pixel;
        }
      }
    }
  }
}

void plume::Minimap::press(const InputArea::PointerData& data) {
  if (data.button != BTN_LEFT) {
    return;
  }
  m_dragging = data.pressed;
  if (data.pressed) {
    const double y = data.localY;
    m_dragTop = m_top;
    if (y < m_geometry.sliderTop || y >= m_geometry.sliderTop + m_geometry.sliderHeight) {
      const double line = (m_geometry.offset + y) / m_geometry.lineHeight;
      m_dragTop = std::clamp(line - m_shown * 0.5, 0.0, m_last);
      if (m_onScroll) {
        m_onScroll(m_dragTop);
      }
    }
    m_dragY = data.localY;
  }
  updateSlider();
}

void plume::Minimap::motion(const InputArea::PointerData& data) {
  if (!m_dragging || !m_onScroll) {
    return;
  }
  const double top = m_dragTop + (data.localY - m_dragY) * m_geometry.linesPerPixel;
  m_onScroll(std::clamp(top, 0.0, m_last));
}
