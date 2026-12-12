// SPDX-License-Identifier: GPL-3.0-or-later
// The player-facing view of an sh::menu::Controller: draws it in the pause menu's look (centred header,
// "[Label]" / "_Label" rows, value column on the right with arrows, scroll arrows, a dropdown list over
// the same area, one help line at the bottom) and turns the pointer position into a hover row.
// Everything is drawn through MenuCanvas, so the text layer underneath can be replaced without touching the view.
#pragma once

#include <cstdint>
#include <functional>
#include <map>
#include <string>
#include <vector>
#include <string_view>

#include "engine/menu/menu_layout.h"
#include "engine/menu/menu_model.h"
#include "engine/menu/touch_scroll.h"

namespace sh::menu {

enum class Tone { Normal, Dim, Info, Header, Group, Warning, Good };
// Full: the glyphs' own size, whatever the screen mode does to rows (every row of the Options look, notes included:
// a long label goes on over more lines instead). Fit: the size set_fit_scale picked. Small: a note row's
// (RowDef::small) outside the Options look, about two thirds of a row.
enum class TextSize { Row, Help, Full, Fit, Small, Half };
// List: a compact list (rows left, value column right). Pause: the pause menu's look (rows centred under a
// blinking header, no value column, no help line). Options: the game's own Options screen (heading at the
// top, a bullet per row, the gliding gold underline, values in a column, volume-style bars for sliders).
enum class Style { List, Pause, Options };

// A localized string ready for the canvas. A literal (text that is not a key) is drawn as it is.
struct Label {
    std::string text;
    bool verbatim = false;
};

class MenuCanvas {
public:
    virtual ~MenuCanvas() = default;
    // Key -> the active language's text; anything else -> the text as it is. A key that no language
    // layer has comes back as the key itself (so a missing string is visible), as a literal.
    virtual Label localize(std::string_view key_or_literal) = 0;
    // Data text (a value, a Lua string without a key): drawn as it is.
    virtual Label literal(std::string_view text) = 0;
    virtual int text_width(const Label& s, TextSize size) = 0;
    virtual void text(int x, int y, TextSize size, Tone tone, const Label& s) = 0;
    // Draws `s` inside max_w: cut with "..." or, when `pan`, scrolling to its end. Returns the width drawn.
    virtual int fitted(int x, int y, TextSize size, Tone tone, const Label& s, int max_w, bool pan) = 0;
    // `s` as it will be drawn (translated, folded to the font): a literal that can be cut into lines.
    virtual Label as_drawn(const Label& s) { return s; }
    // Q12 size of TextSize::Fit, and the smallest the canvas still draws legibly.
    virtual void set_fit_scale(int /*q12*/) {}
    virtual int min_fit_scale() { return 4096; }
    // The smallest size a single note row (a row without a value) may take to stay whole: the help line's.
    virtual int min_note_scale() { return min_fit_scale(); }
    virtual void centred(int cx, int y, TextSize size, Tone tone, const Label& s) = 0;
    virtual void highlight(int x0, int x1, int y_bottom) = 0;
    virtual void value_arrows(int x_left, int x_right, int y) = 0;
    virtual void scroll_arrow(int cx, int y, bool up, bool enabled) = 0;
    // The options look's row marker; x is its left edge, y the row's label y.
    virtual void bullet(int /*x*/, int /*y*/, bool /*selected*/) {}
    // A bar of `notches` filled to `fraction` (0..1) from x, beside a row at y.
    // `scale` (Q12) is the row's text size.
    virtual void bar(int /*x*/, int /*y*/, int /*notches*/, double /*fraction*/, int /*scale*/) {}
    // The bar as a level meter (RowView::meter): coloured for under or over its threshold, the threshold marked.
    virtual void meter(int x, int y, int notches, double fraction, const BarMeter& /*meter*/, int scale) {
        bar(x, y, notches, fraction, scale);
    }
    // A darkening veil under the menu (the menu is drawn over the running game).
    virtual void veil() {}
    // Plain black under the menu, over whatever the screen showed (MenuDef::background).
    virtual void blackout() {}
    // A touch screen: the faint band of the row a finger presses, x0..x1 by y_top..y_bottom.
    virtual void press_band(int /*x0*/, int /*x1*/, int /*y_top*/, int /*y_bottom*/) {}
    // A padlock (a table cell "@lock": a room with a password) whose left edge is x, on the text line at y.
    virtual void lock(int /*x*/, int /*y*/, int /*scale*/) {}
    // A green check mark (a room with mods), at the rows' text size `scale` (Q12).
    virtual void check(int /*x*/, int /*y*/, int /*scale*/) {}
    // The mark of the column a table is sorted by, centred on cx.
    virtual void sort_mark(int /*cx*/, int /*y*/, bool /*up*/, int /*scale*/) {}
    // A touch screen: the bar beside a list that scrolls, x by y0..y1; the thumb is the shown share of the rows
    // (`first` and `shown` in rows of `total`).
    virtual void scroll_bar(int /*x*/, int /*y0*/, int /*y1*/, int /*first*/, int /*shown*/, int /*total*/) {}
    // The picture under the menu (MenuDef::background), over the blackout; `span` is the menu space on the window.
    // Left of `text_right` and under `text_below` the text lies: the picture is kept dark there.
    virtual void picture(const Background& /*bg*/, const Span& /*span*/, int /*text_right*/, int /*text_below*/) {}
    // A bar button of a tab or button bar under a label at y, x0..x1 wide: 0 normal, 1 the tab shown, 2 selected,
    // 3 disabled. `scale` (Q12) is the label's text size.
    virtual void bar_button(int /*x0*/, int /*x1*/, int /*y*/, int /*state*/, int /*scale*/) {}
    // Sliders may be drawn on the overlay in whole screen pixels: nothing is drawn over the rows (no list, question
    // or dialog over them).
    virtual void set_bars_on_top(bool /*on*/) {}
    // A tab bar that scrolls: its bands fade out towards x_lo and x_hi over `fade` units (0: none).
    virtual void set_bar_fade(int /*x_lo*/, int /*x_hi*/, int /*fade*/) {}
    // Text cut to x_lo..x_hi a glyph at a time, the glyphs within `fade` of an end dimmed (a tab half out of its
    // bar); a right-to-left text shows only whole.
    virtual void text_span(int x, int y, TextSize size, Tone tone, const Label& s, int /*x_lo*/, int /*x_hi*/,
                           int /*fade*/) {
        text(x, y, size, tone, s);
    }
    // The box under a dialog.
    virtual void dialog_box(int /*x0*/, int /*y0*/, int /*x1*/, int /*y1*/) {}
    // The arrow of a row that opens a page, its tip at x (pointing left: a tab bar's hidden tabs on that side).
    virtual void page_arrow(int /*x*/, int /*y*/, bool /*left*/, int /*scale*/) {}
    // The selected row of a page with chrome: an outlined box over a darkened ground.
    virtual void row_frame(int /*x0*/, int /*y0*/, int /*x1*/, int /*y1*/) {}
    // The box of a line to type into (a Text row's value), outlined brighter while it is typed into.
    virtual void field_box(int /*x0*/, int /*y0*/, int /*x1*/, int /*y1*/, bool /*active*/) {}
    // A small triangle beside the selected row's value on such a page, its tip at x.
    virtual void value_triangle(int /*x*/, int /*y*/, bool /*left*/, int /*scale*/) {}
    // Q12 size of TextSize::Full: a page with the Options look's chrome draws all its text one size smaller.
    virtual void set_full_scale(int /*q12*/) {}
    // A thin rule from x0 to x1 at y.
    virtual void rule(int /*x0*/, int /*x1*/, int /*y*/) {}
    // While rows scroll freely (a finger, the wheel) a line of them is drawn only where it lies wholly between y0
    // and y1 (it would run into the heading or the help); y1 <= y0: everything is drawn.
    virtual void set_row_clip(int /*y0*/, int /*y1*/) {}
    // A character's portrait (RowDef::portrait), its top left corner at x, y and `size` units square; nothing while
    // the picture is not ready.
    virtual void portrait(int /*x*/, int /*y*/, int /*size*/, const std::string& /*type*/) {}
    // The whole picture of a character, as large as fits the box and standing on its bottom edge.
    virtual void portrait_box(int /*x*/, int /*y*/, int /*w*/, int /*h*/, const std::string& /*type*/) {}
    // Geometry for the current screen mode (row pitch and window follow the text scale).
    virtual Metrics metrics() = 0;
};

// A character's picture for RowDef::portrait: rows top first, `rgba` null while it is not ready. The pointer stays
// valid while the same picture is returned.
struct PortraitPicture {
    const std::uint8_t* rgba = nullptr;
    int width = 0, height = 0;
};
// The on-screen keyboard (Controller::keyboard) in a box over the screen, `span` the menu space shown: `title` (a text
// key or a literal) names the line, typed so far, as stars when `secret`. The canvas's full scale is left at the
// keyboard's: the caller sets its own.
void draw_screen_keyboard(MenuCanvas& canvas, const ScreenKeyboard& kb, const std::string& title,
                          const std::string& line, bool secret, const Span& span);
// Where the menus find portraits (a feature that draws them sets it; without one no portrait is drawn).
void set_portrait_source(std::function<PortraitPicture(const std::string& type)> source);

// A MenuCanvas on the game's menu text layer (Nm_*), the look of the pause menu.
MenuCanvas& nm_canvas();

// A 2D screen drawn this frame asks the present path for the whole window instead of the 4:3
// pillarbox (the 320-wide menu space stays centred, the sides show what is drawn there, black by
// default). Call every frame the screen draws; returns how many 4:3 frames wide the window is (1 when
// the screen stays 4:3: a 3D frame under it, native render, a window 4:3 or narrower).
float claim_full_width();

class MenuView {
public:
    explicit MenuView(MenuCanvas& canvas) : canvas_(&canvas) {}

    // Sets the controller's window to what the canvas can show, and on a touch screen moves the list with the finger
    // (the controller's top follows); call once a frame, before update and draw.
    void fit(Controller& c);
    // The visible-row index under the pointer (mouse in the canvas' space), or -1.
    int hover_row(const Controller& c, int mouse_x, int mouse_y) const;
    void draw(const Controller& c);

    void set_style(Style s) { style_ = s; }
    // Pause style: the header blinks; the host calls this each frame.
    void set_header_visible(bool v) { header_visible_ = v; }
    // Options or Pause style over the running game (the debug menu, a multiplayer game's menu): a veil goes under it.
    void set_veil(bool v) { veil_ = v; }
    // Which Yes / No answer of the confirm question is under the pointer (0 Yes, 1 No), or -1.
    int hover_answer(const Controller& c, int mouse_x, int mouse_y) const;
    // Where the pointer is along the bar of visible row `hover_row` (0..1, Options look, last draw); < 0 off it.
    double bar_share(int hover_row, int mouse_x, int mouse_y) const;
    // The pointer's part of `mi` (the hover row and answer, the tab and the bar button under it; on a touch screen the
    // finger's taps, its bar presses and drags, and no hover while it only moves), from the pointer as nm::read_input
    // gives it. The first input after the menu was opened drops its confirm, click and Enter: they are the press that
    // opened the menu (a title entry, a row of another screen), not a choice in it.
    void pointer_input(const Controller& c, bool pointer, int x, int y, MenuInput& mi) const;

private:
    // The mouse on the bars and the value arrows: a click or a drag on a bar sets it, the arrows and the wheel over
    // a bar step it.
    void mouse_bars(const Controller& c, bool pointer, int x, int y, MenuInput& mi) const;
    // A cell held down (a mouse button or a finger) presses again, faster and faster.
    void cell_repeat(MenuInput& mi) const;
    // Moves the tab bar's scroll: the tab shown into view, a finger's or the mouse's drag, the wheel. `starts` and
    // `widths` of the tabs from the bar's start, `range` how far it scrolls, `room` its width on screen.
    void scroll_tabs(const Controller& c, const std::vector<int>& starts, const std::vector<int>& widths, int active,
                     int range, int room);
    struct Box {
        int x0 = 0, y0 = 0, x1 = 0, y1 = 0;
        bool contains(int x, int y) const { return x >= x0 && x < x1 && y >= y0 && y < y1; }
    };
    // The chrome of the Options look: the tab bar at the top, the bar of buttons at the bottom, a dialog's box.
    // Read from the controller once a frame (fit, draw) so that metrics() can place the rows around them.
    void read_chrome(const Controller& c);
    bool chrome() const { return has_tabs_ || has_buttons_ || dialog_; }
    // The Options look's sizes at the page's text size (zoom_): a page with chrome has the rows, tabs and buttons
    // one even size smaller where the window has the lines for it, as the reference screen.
    int zoomed(int v) const { return (v * zoom_) >> 12; }
    int line_pitch() const;
    // The Options look's selection: the bullet and underline, or with chrome a framed bar over the whole row.
    void mark_row(int y, int label_end, bool selected);
    void draw_tabs(const Controller& c);
    void draw_buttons(const Controller& c);
    // The box of a dialog page for its number of rows; the rows, title and buttons go inside it.
    Box dialog_place(int rows) const;
    // A label centred on a bar button x0..x1 at y, cut to fit.
    void bar_label(int x0, int x1, int y, const Label& label, Tone tone);

    Metrics metrics() const;
    void draw_confirm(const Controller& c);
    void draw_marked(int cx, int y, Tone tone, const Label& label, bool selected, TextSize size);
    void draw_rows(const Controller& c, const Metrics& m);
    void draw_dropdown(const Controller& c, const Metrics& m);
    void draw_row(const RowView& r, int y, bool selected, const Metrics& m);
    void draw_options(const Controller& c, const Metrics& m);
    // Returns the height on the screen of the row's value (y, or the line under the label).
    int draw_options_row(const RowView& r, int y, bool selected, const RowPlace& place);
    void draw_keyboard(const Controller& c);  // in place of the page, as draw_confirm
    // The character a choice row with a portrait value (RowDef::portrait = true) holds, large, at the right of the
    // rows next to it that leave that place free; `rows` are the rows drawn, top first.
    struct RowExtent {
        int top = 0, bottom = 0, end = 0;  // the row's box and the right end of what it drew
        const std::string* portrait = nullptr;
    };
    void draw_large_portrait(const std::vector<RowExtent>& rows);
    // A character's portrait (RowDef::portrait) at x on the row at y; returns the room it takes (0: no portrait).
    int draw_portrait(const std::string& type, int x, int y);
    int portrait_room() const;
    // A row of a table (RowDef::cells): the label, then the cells in columns from the right.
    int draw_cells_row(const RowView& r, int y, bool selected);
    // Where a table's columns lie: the label from label_x to label_end, cell i from x0[i] to x1[i] (x0 = x1 = 0: left
    // out where the window is too narrow).
    struct CellPlaces {
        int label_x = 0, label_end = 0;
        std::vector<int> x0, x1;
    };
    CellPlaces cell_places(const RowDef& d) const;
    // The column (RowDef::on_cell) under x on a table's row.
    int cell_at(const RowDef& d, int x) const;
    // The value column of an Options page and the room of each row's label: computed from the rows before the page
    // is measured (fit) and drawn, kept in layout_in_ / layout_.
    void options_layout(const std::vector<RowView>& rows, const std::string& title);
    // An Options row's label as drawn: one line, or several when it is longer than the room beside its value.
    std::vector<std::string> label_lines(const RowView& r) const;
    // The width an Options row's label may take: up to the value column, or the whole row without a value.
    int label_room(const RowView& r) const;
    // A label with a word longer than the room beside the value takes the whole row; the value goes on the next line.
    bool value_below(const RowView& r) const;
    // Q12 size of an Options row against the page's: below 4096 when its label would wrap or its value pan at the
    // page's size but the whole row fits on one line a little smaller (never below what the canvas draws legibly).
    int row_squeeze(const RowView& r) const;
    std::vector<std::string> wrap_label(const std::string& text, int room) const;
    // Where the scroll arrows of the Options look go: at the right of the list, clear of the heading.
    int options_arrow_x() const;
    void report_layout(const Controller& c, const std::vector<RowView>& rows);
    Label value_label(const RowView& r) const;
    int options_right() const;
    int options_shift() const;  // the rows' move left on a wide window (0 at 4:3)
    int options_bullet_x() const;
    int options_label_x() const;
    // The help of the selected row, wrapped to the help area's width (the Options look uses the whole span).
    std::vector<std::string> help_lines(const std::string& help,
                                        const std::vector<std::pair<std::string, std::string>>* args = nullptr);
    int help_pitch() const;
    // Under chrome: the help's first line (room for the page's longest help over the bottom bar) and its left edge.
    int help_top(const Metrics& m) const;
    int help_left() const;
    int help_right() const;
    void draw_help(const std::vector<std::string>& lines, const Metrics& m);
    // A touch screen's rows: taller, tapped anywhere across the screen, a pressed band and a scroll bar.
    bool touch_rows() const;
    // The rows scroll by any amount, not row by row: a finger's drag and glide, the wheel (Options and Pause styles).
    bool smooth_rows() const;
    void follow_finger(Controller& c);
    // The canvas's row clip for the window of rows, while they stand off a whole row.
    void clip_rows(const Metrics& m);
    // The toasts keep off the list, the tab bar, the buttons and a dialog (engine/debug toast_queue.h).
    void keep_toasts_off(const Metrics& m) const;
    // The rows of a list drawn from `top`, moved up by the finger's part-row offset: a row half out of the window
    // is left out.
    Window list_window(const Metrics& m, int count, int top, const std::vector<int>& heights = {}) const;
    void draw_touch_aids(const Window& w, int count, int top, const Metrics& m, const std::vector<int>& heights = {});

    // Rows of their own heights (RowDef::small notes, in the List and Options looks; labels on several lines, in the
    // Options look).
    bool row_heights_apply() const { return style_ == Style::List || style_ == Style::Options; }
    int small_pitch(const Metrics& m, const RowView& r) const;
    // A note's text: in the Options look as large as every other row (one size for the whole page), else smaller.
    TextSize note_size(const RowView& r) const;
    int note_glyphs(const RowView& r) const;
    // The heights of `rows`; empty when every row is one pitch tall.
    std::vector<int> row_heights(const std::vector<RowView>& rows, const Metrics& m) const;
    int row_height(const RowView& r, const Metrics& m) const;
    // Where a note's text starts and how wide it may be.
    int note_x(const Metrics& m) const;
    int note_width(const Metrics& m) const;
    // The label of a row as drawn: translated, its RowDef::args put in, a path's last component for Cut::Path.
    Label row_label(const RowDef& d) const;
    // A note's label and value as one line, drawn as it is.
    Label note_text(const RowView& r) const;
    std::vector<std::string> note_lines(const RowView& r, int width) const;
    void draw_note(const RowView& r, const Slot& s, const Metrics& m);
    // Draws `s` inside max_w the way `cut` says; returns the width drawn.
    int draw_cut(int x, int y, TextSize size, Tone tone, const Label& s, int max_w, Cut cut);

    static constexpr int kMenuWidth = 320;  // the menu space's width at 4:3

    MenuCanvas* canvas_;
    Span span_{0, kMenuWidth};  // the menu space's x range on screen, from the last draw
    Style style_ = Style::List;
    bool header_visible_ = true;
    bool veil_ = false;
    int help_lines_ = 0;        // most help lines of any row on the page (from fit): the help area's height
    std::string widths_page_;   // the page visit (title and window shape) the memory below belongs to
    // Widest value seen per row of the page, so the layout does not jump back and forth as values change.
    std::map<std::string, int> value_widths_;
    ColumnInput layout_in_;  // the last options_layout: its rows are the page's visible rows in order
    ColumnLayout layout_;
    std::map<std::string, std::string> reported_;  // page -> the layout fault last logged for it
    struct BarPlace {
        int slot = 0;  // visible-row index (as hover_row counts)
        int x0 = 0, x1 = 0, y = 0;
    };
    std::vector<BarPlace> bars_;  // the bars of the last draw
    int row_end_ = 0;             // the right end of what draw_options_row drew last
    Box large_portrait_;          // where draw_large_portrait drew last (rows beside it keep their frames short)

    // The touch screen's list (follow_finger): which list it is, its scroll, the part of a row it shows past the
    // controller's top (menu lines), the clock of the last frame, and where the finger landed.
    TouchScroll scroll_;
    std::string scroll_list_;
    int shift_ = 0;
    double scroll_clock_ = -1.0;
    bool finger_down_ = false;
    int list_top_ = 0;             // the controller's top as the free scroll left it: another top is the keys'
    double wheel_target_ = -1.0;   // where the wheel sends the rows (eased in); < 0: nowhere
    mutable int wheel_lines_ = 0;  // wheel notches over the rows not yet applied
    int press_bar_slot_ = -1;  // the finger landed on this visible row's bar: a sideways drag sets it

    bool has_tabs_ = false;
    bool has_buttons_ = false;
    int zoom_ = 4096;          // Q12 size of the Options look's text (read_chrome)
    int bar_zoom_ = 4096;      // the tab bar's and the buttons' (a dense page's rows are smaller than its bars)
    bool dense_ = false;       // MenuDef::dense
    int page_rows_ = 0;        // the rows of the page shown (read_chrome): the chrome's pitch spreads them
    int page_extra_ = 0;       // the lines its taller rows take past one pitch each (fit)
    bool picture_ = false;     // a picture lies under the page: the rows keep to its left
    bool on_tab_ = false;      // the page is one of its bar's tabs (no title of its own under the bar)
    bool dialog_ = false;      // the page is a dialog: drawn in a box
    int dialog_rows_ = 0;      // its rows (the box's height)
    int dialog_fit_rows_ = 0;  // the pitches its rows take, as fit measured them (0: not measured)
    Box dialog_box_;
    // The tab bar's sideways scroll (scroll_tabs): its offset in menu units, the bar it belongs to, the tab last
    // brought into view, a target the offset eases to (< 0 none), the press that may drag it, and the wheel's notches
    // over it since the last draw.
    TouchScroll tab_scroll_;
    std::string tab_key_;
    int tab_seen_active_ = -1;
    double tab_target_ = -1.0;
    double tab_clock_ = -1.0;
    bool tab_down_ = false, tab_grabbed_ = false, tab_dragging_ = false;
    int tab_press_x_ = 0;
    Box tab_bar_;
    mutable int tab_wheel_ = 0;
    std::vector<Box> tab_boxes_;  // the tabs of the last draw (index into Controller::tabs(), -1 none)
    std::vector<int> tab_index_;
    std::vector<Box> button_boxes_;
    std::vector<Box> row_boxes_;           // the rows drawn this frame (menu units), for the toasts to keep off
    Box tab_left_, tab_right_;             // the arrows of a bar that scrolls (empty: none)
    Box value_left_, value_right_;         // the arrows around the selected row's value (empty: none), a click steps
    mutable int hover_tab_ = -1;           // the tab under the mouse (index into Controller::tabs()): it pulses
    mutable int mouse_bar_slot_ = -1;      // the mouse button went down on this visible row's bar: a drag sets it
    mutable int mouse_arrow_ = 0;          // a value arrow held down: -1 the left one, 1 the right one
    mutable double arrow_next_ = 0.0;      // when it steps again (seconds_now())
    mutable int cell_row_ = -1, cell_col_ = -1;  // the cell held down (cell_repeat), -1: none
    mutable double cell_next_ = 0.0, cell_step_ = 0.0;
    mutable bool cell_fired_ = false;      // it pressed again at least once
    mutable std::uint64_t seen_open_ = 0;  // Controller::opened() at the last pointer_input
};

// Whether `s` is a text key (dotted lower-case identifier like ui.menu.on) rather than a literal.
bool looks_like_key(std::string_view s);

}  // namespace sh::menu
