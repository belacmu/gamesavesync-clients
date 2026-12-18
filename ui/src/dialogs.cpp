#include "nav.hpp"

#include <algorithm>

namespace gssui
{
    namespace
    {
        class Dialog : public Screen
        {
            public:
                Dialog(std::string title, std::string body, std::vector<DialogButton> buttons, std::function<void(Ctx &, int)> choose, Tone tone, int focus = -1)
                    : m_title(std::move(title)), m_body(std::move(body)), m_buttons(std::move(buttons)), m_choose(std::move(choose)), m_tone(tone)
                {
                    m_focus = focus >= 0 && focus < static_cast<int>(m_buttons.size()) ? focus : static_cast<int>(m_buttons.size()) - 1;
                    if (m_focus < 0) { m_focus = 0; }
                }
                std::string title(const Model &) const override { return m_title; }
                bool modal() const override { return true; }
                std::vector<Hint> hints(const Model &) const override { return {}; }

                void draw(Frame &f, Rect, Ctx &) override
                {
                    Canvas &c = f.canvas;
                    const int boxW = std::min(f.m.u(780), c.width() - f.m.u(60));
                    const int pad  = f.m.u(32);
                    const auto lines = c.wrap(m_body, f.m.body(), boxW - pad * 2);
                    const int bodyH  = static_cast<int>(lines.size()) * (c.line_height(f.m.body()) + f.m.u(4));
                    const int btnH   = f.m.u(60);
                    const int boxH   = pad + c.line_height(f.m.large()) + f.m.u(16) + bodyH + f.m.u(28) + btnH + pad;
                    const Rect box{(c.width() - boxW) / 2, std::max(f.m.u(20), (c.height() - boxH) / 2), boxW, boxH};
                    c.fill_round(box, f.m.u(18), f.theme.panel);
                    c.stroke_round(box, f.m.u(18), f.m.u(3), m_tone == Tone::Neutral ? f.theme.line : f.tone_color(m_tone));
                    int y = box.y + pad;
                    c.text(box.x + pad, y, c.fit(m_title, f.m.large(), boxW - pad * 2), f.m.large(), f.theme.text);
                    y += c.line_height(f.m.large()) + f.m.u(16);
                    for (const std::string &line : lines) { c.text(box.x + pad, y, line, f.m.body(), f.theme.text_dim); y += c.line_height(f.m.body()) + f.m.u(4); }
                    y += f.m.u(28);
                    const int count = static_cast<int>(m_buttons.size());
                    const int gap   = f.m.u(16);
                    const int btnW  = (boxW - pad * 2 - gap * (count - 1)) / std::max(1, count);
                    for (int i = 0; i < count; ++i)
                    {
                        const Rect r{box.x + pad + i * (btnW + gap), y, btnW, btnH};
                        draw_button(f, r, m_buttons[static_cast<size_t>(i)].label, i == m_focus, m_buttons[static_cast<size_t>(i)].tone);
                        f.hit(r, i);
                    }
                }

                void key(Ctx &ctx, Key k) override
                {
                    const int count = static_cast<int>(m_buttons.size());
                    if (k == Key::Left || k == Key::Up) { m_focus = std::max(0, m_focus - 1); }
                    else if (k == Key::Right || k == Key::Down) { m_focus = std::min(count - 1, m_focus + 1); }
                    else if (k == Key::Accept) { finish(ctx, m_focus); }
                    else if (k == Key::Back) { finish(ctx, -1); }
                }
                void hit(Ctx &ctx, int id) override { finish(ctx, id); }

            private:
                void finish(Ctx &ctx, int index)
                {
                    ctx.nav.pop();
                    if (m_choose) { m_choose(ctx, index); }
                }
                std::string m_title, m_body;
                std::vector<DialogButton> m_buttons;
                std::function<void(Ctx &, int)> m_choose;
                Tone m_tone;
                int m_focus{0};
        };

        // ---- on-screen keyboard ----------------------------------------------------------------------------------
        class TextInput : public Screen
        {
            public:
                TextInput(std::string title, std::string initial, size_t maxLength, std::function<void(Ctx &, const std::string &)> done)
                    : m_title(std::move(title)), m_text(std::move(initial)), m_max(maxLength), m_done(std::move(done)) {}
                std::string title(const Model &) const override { return m_title; }
                bool modal() const override { return true; }

                void draw(Frame &f, Rect, Ctx &) override
                {
                    Canvas &c = f.canvas;
                    const int boxW = std::min(f.m.u(980), c.width() - f.m.u(40));
                    const int pad  = f.m.u(24);
                    const int keyH = f.m.u(54), gap = f.m.u(8);
                    const int boxH = pad + c.line_height(f.m.large()) + f.m.u(12) + f.m.u(64) + f.m.u(16) + 5 * (keyH + gap) + pad;
                    const Rect box{(c.width() - boxW) / 2, std::max(f.m.u(10), (c.height() - boxH) / 2), boxW, boxH};
                    c.fill_round(box, f.m.u(18), f.theme.panel);
                    c.stroke_round(box, f.m.u(18), f.m.u(3), f.theme.line);
                    int y = box.y + pad;
                    c.text(box.x + pad, y, m_title, f.m.large(), f.theme.text);
                    y += c.line_height(f.m.large()) + f.m.u(12);
                    const Rect field{box.x + pad, y, boxW - pad * 2, f.m.u(64)};
                    c.fill_round(field, f.m.u(10), f.theme.background);
                    c.stroke_round(field, f.m.u(10), f.m.u(2), f.theme.accent);
                    const int tw = c.text_width(m_text, f.m.large());
                    c.text(field.x + f.m.u(16), field.y + (field.h - c.line_height(f.m.large())) / 2, m_text, f.m.large(), f.theme.text);
                    if (static_cast<int>(f.time * 2) % 2 == 0) { c.fill({field.x + f.m.u(18) + tw, field.y + f.m.u(12), f.m.u(3), field.h - f.m.u(24)}, f.theme.accent); }
                    y = field.bottom() + f.m.u(16);

                    const int rowsN = static_cast<int>(rows().size());
                    for (int r = 0; r < rowsN; ++r)
                    {
                        const auto &row = rows()[static_cast<size_t>(r)];
                        const int cols  = static_cast<int>(row.size());
                        const int keyW  = (boxW - pad * 2 - gap * (cols - 1)) / cols;
                        for (int k = 0; k < cols; ++k)
                        {
                            const Rect kr{box.x + pad + k * (keyW + gap), y, keyW, keyH};
                            const bool focused = r == m_row && k == m_col;
                            std::string label  = row[static_cast<size_t>(k)];
                            const bool special = label.size() > 1;
                            if (label == "Shift" && m_shift) { label = "SHIFT"; }
                            if (!special && m_shift) { for (char &ch : label) { ch = static_cast<char>(std::toupper(static_cast<unsigned char>(ch))); } }
                            const Tone tone = label == "OK" ? Tone::Good : (label == "Cancel" ? Tone::Bad : Tone::Neutral);
                            if (special || focused)
                            {
                                draw_button(f, kr, label, focused, special ? (tone == Tone::Neutral ? Tone::Accent : tone) : Tone::Accent);
                            }
                            else
                            {
                                c.fill_round(kr, f.m.u(10), f.theme.panel_focus);
                                const TextStyle st = f.m.large();
                                c.text(kr.x + (kr.w - c.text_width(label, st)) / 2, kr.y + (kr.h - c.line_height(st)) / 2, label, st, f.theme.text);
                            }
                            f.hit(kr, r * 100 + k);
                        }
                        y += keyH + gap;
                    }
                }

                std::vector<Hint> hints(const Model &) const override { return {}; }
                bool uses_menu() const override { return true; }    // + finishes typing, as on the console's own keyboard

                void key(Ctx &ctx, Key k) override
                {
                    const int rowsN = static_cast<int>(rows().size());
                    if (k == Key::Up) { m_row = (m_row + rowsN - 1) % rowsN; clamp_col(); m_typing = false; }
                    else if (k == Key::Down) { m_row = (m_row + 1) % rowsN; clamp_col(); m_typing = false; }
                    else if (k == Key::Left) { m_col = (m_col + cols_in(m_row) - 1) % cols_in(m_row); m_typing = false; }
                    else if (k == Key::Right) { m_col = (m_col + 1) % cols_in(m_row); m_typing = false; }
                    else if (k == Key::Accept) { if (m_typing) { finish(ctx, true); } else { press(ctx, rows()[static_cast<size_t>(m_row)][static_cast<size_t>(m_col)]); } }
                    else if (k == Key::Back) { finish(ctx, false); }
                    else if (k == Key::Alt1) { m_shift = !m_shift; }
                    else if (k == Key::Alt2 || k == Key::Backspace) { pop_char(); }
                    else if (k == Key::Menu) { finish(ctx, true); }
                }
                void text(Ctx &, uint32_t ch) override
                {
                    if (ch < 32 || ch == 127) { return; }
                    m_typing = true;
                    add_codepoint(ch);
                }
                void hit(Ctx &ctx, int id) override { m_row = id / 100; m_col = id % 100; clamp_col(); press(ctx, rows()[static_cast<size_t>(m_row)][static_cast<size_t>(m_col)]); }
                bool animated() const override { return true; }

            private:
                // The letters page, and the symbols page ("Symbols" / "Letters" in the bottom row): a save filter needs `*` and `,`, a folder needs `/`.
                const std::vector<std::vector<std::string>> &rows() const
                {
                    static const std::vector<std::vector<std::string>> letters = {
                        {"1", "2", "3", "4", "5", "6", "7", "8", "9", "0"},
                        {"q", "w", "e", "r", "t", "y", "u", "i", "o", "p"},
                        {"a", "s", "d", "f", "g", "h", "j", "k", "l", "-"},
                        {"z", "x", "c", "v", "b", "n", "m", ".", "_", "'"},
                        {"Shift", "Symbols", "Space", "Delete", "Cancel", "OK"}};
                    static const std::vector<std::vector<std::string>> symbols = {
                        {"!", "@", "#", "$", "%", "^", "&", "*", "(", ")"},
                        {"/", "\\", ":", ";", "?", "\"", "<", ">", "|", "~"},
                        {"+", "=", "[", "]", "{", "}", "`", ",", "-", "_"},
                        {".", "'"},
                        {"Letters", "Space", "Delete", "Cancel", "OK"}};
                    return m_symbols ? symbols : letters;
                }
                int cols_in(int row) const { return static_cast<int>(rows()[static_cast<size_t>(row)].size()); }
                void clamp_col() { m_col = std::min(m_col, cols_in(m_row) - 1); }
                void add_codepoint(uint32_t ch)
                {
                    if (m_text.size() >= m_max) { return; }
                    if (ch < 0x80) { m_text.push_back(static_cast<char>(ch)); }
                    else if (ch < 0x800) { m_text.push_back(static_cast<char>(0xC0 | (ch >> 6))); m_text.push_back(static_cast<char>(0x80 | (ch & 0x3F))); }
                    else { m_text.push_back(static_cast<char>(0xE0 | (ch >> 12))); m_text.push_back(static_cast<char>(0x80 | ((ch >> 6) & 0x3F))); m_text.push_back(static_cast<char>(0x80 | (ch & 0x3F))); }
                }
                void pop_char()
                {
                    while (!m_text.empty() && (static_cast<unsigned char>(m_text.back()) & 0xC0) == 0x80) { m_text.pop_back(); }
                    if (!m_text.empty()) { m_text.pop_back(); }
                }
                void press(Ctx &ctx, const std::string &label)
                {
                    if (label == "Shift") { m_shift = !m_shift; }
                    else if (label == "Symbols" || label == "Letters") { m_symbols = label == "Symbols"; m_shift = false; clamp_col(); }
                    else if (label == "Space") { add_codepoint(' '); }
                    else if (label == "Delete") { pop_char(); }
                    else if (label == "Cancel") { finish(ctx, false); }
                    else if (label == "OK") { finish(ctx, true); }
                    else
                    {
                        char ch = label[0];
                        if (m_shift) { ch = static_cast<char>(std::toupper(static_cast<unsigned char>(ch))); m_shift = false; }
                        add_codepoint(static_cast<uint32_t>(static_cast<unsigned char>(ch)));
                    }
                }
                void finish(Ctx &ctx, bool ok)
                {
                    ctx.nav.pop();
                    if (ok && m_done) { m_done(ctx, m_text); }
                }

                std::string m_title, m_text;
                size_t m_max;
                std::function<void(Ctx &, const std::string &)> m_done;
                int m_row{1}, m_col{0};
                bool m_shift{false}, m_typing{false}, m_symbols{false};
        };
    } // namespace

    std::unique_ptr<Screen> make_dialog(const std::string &title, const std::string &body, std::vector<DialogButton> buttons, std::function<void(Ctx &, int)> choose, Tone tone, int focus)
    {
        return std::make_unique<Dialog>(title, body, std::move(buttons), std::move(choose), tone, focus);
    }

    std::unique_ptr<Screen> make_message(const std::string &title, const std::string &body, Tone tone)
    {
        return std::make_unique<Dialog>(title, body, std::vector<DialogButton>{{"OK", Tone::Accent}}, nullptr, tone);
    }

    std::unique_ptr<Screen> make_text_input(const std::string &title, const std::string &initial, size_t maxLength, std::function<void(Ctx &, const std::string &)> done)
    {
        return std::make_unique<TextInput>(title, initial, maxLength, std::move(done));
    }
} // namespace gssui
