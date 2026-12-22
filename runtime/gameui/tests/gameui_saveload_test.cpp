// Unit tests for the modern Save / Load screen (SaveLoadScreen), the slot reader (readSaveSlots), the title menu
// (TitleScreen) and PauseScreen's embedded Options mode (PauseConfig::rootPage). Synthetic data only.
#include <cmath>
#include <cstdio>
#include <algorithm>
#include <cstring>
#include <string>
#include <vector>

#include "gameui/Addresses.h"
#include "gameui/MenuText.h"
#include "gameui/SaveLoadScreen.h"
#include "gameui/SaveSlots.h"
#include "gameui/TitleScreen.h"

#include "SettingsFixture.h"

using namespace gameui;

static int g_fail = 0, g_checks = 0;
#define CHECK(c)                                                                                                       \
    do {                                                                                                               \
        ++g_checks;                                                                                                    \
        if (!(c)) {                                                                                                    \
            ++g_fail;                                                                                                  \
            std::printf("FAIL %s:%d  %s\n", __FILE__, __LINE__, #c);                                                   \
        }                                                                                                              \
    } while (0)

namespace {

const Viewport kAspects[] = {{0, 0, 1440, 1080}, {0, 0, 1920, 1080}, {0, 0, 2560, 1080},
                             {0, 0, 3840, 2160}, {0, 0, 1024, 768},  {100, 50, 1600, 900}};
const Viewport kVp{0, 0, 1920, 1080};

UiInput keys(std::initializer_list<UiKey> k) {
    UiInput in;
    in.keys = k;
    return in;
}

UiInput pointer(float x, float y, bool click = false) {
    UiInput in;
    in.pointerValid = in.pointerMoved = true;
    in.pointerX = x;
    in.pointerY = y;
    in.leftClick = in.leftDown = click;
    return in;
}

bool inside(const Rect& inner, const Rect& outer) {
    return inner.x >= outer.x - 0.5f && inner.y >= outer.y - 0.5f && inner.right() <= outer.right() + 0.5f &&
           inner.bottom() <= outer.bottom() + 0.5f;
}

bool overlaps(const Rect& a, const Rect& b) {
    return a.x < b.right() && b.x < a.right() && a.y < b.bottom() && b.y < a.bottom();
}

bool hasText(const DrawList& d, const std::string& s) {
    for (const DrawCmd& c : d.commands())
        if (c.kind == DrawKind::Text && c.text == s)
            return true;
    return false;
}

const DrawCmd* findImage(const DrawList& d, ImageKind k, uint32_t index) {
    for (const DrawCmd& c : d.commands())
        if (c.kind == DrawKind::Image && c.image.kind == k && c.image.index == index)
            return &c;
    return nullptr;
}

template <class O, class K>
int count(const O& o, K k) {
    int n = 0;
    for (const auto& a : o.actions)
        if (a.kind == k)
            ++n;
    return n;
}

template <class O, class K>
const auto* find(const O& o, K k) {
    for (const auto& a : o.actions)
        if (a.kind == k)
            return &a;
    return static_cast<decltype(&o.actions[0])>(nullptr);
}

const HitTarget* target(const std::vector<HitTarget>& ts, TargetKind k, int index) {
    for (const HitTarget& t : ts)
        if (t.id.kind == k && t.id.index == index)
            return &t;
    return nullptr;
}

const Hint* hint(const std::vector<Hint>& hs, Prompt p) {
    for (const Hint& h : hs)
        if (h.prompt == p)
            return &h;
    return nullptr;
}

SaveSlot used(int n, const char* where, int day = 25) {
    SaveSlot s;
    s.number = n;
    s.state = SlotState::Used;
    s.location = where;
    s.time = {2026, 10, day, 16, 23, 5};
    s.preview = {ImageKind::SavePreview, static_cast<uint32_t>(n)};
    return s;
}

SaveSlot empty(int n, SlotState st = SlotState::Empty) {
    SaveSlot s;
    s.number = n;
    s.state = st;
    return s;
}

// Page `page` of four: used, empty, used, empty (numbers page * 4 + 1 ..).
SaveSlotsState page(int page = 0, int pages = 1) {
    SaveSlotsState st;
    st.page = page;
    st.pageCount = pages;
    const int b = page * 4;
    st.slots = {used(b + 1, "Surdana"), empty(b + 2), used(b + 3, "Wartok Canyon", 24), empty(b + 4)};
    st.nativeRow = 0;
    return st;
}

// ---- reader ----

struct Ram {
    std::vector<uint8_t> b = std::vector<uint8_t>(0x400000, 0);
    void put32(uint32_t a, uint32_t v) { std::memcpy(&b[a], &v, 4); }
    void str(uint32_t a, const char* s) { std::memcpy(&b[a], s, std::strlen(s) + 1); }
};

void testReader() {
    namespace su = addr::saveui;
    Ram r;
    const uint32_t scr = 0x200000, ents = 0x210000;
    r.put32(scr + addr::screen::kId, su::kScreenSave);
    r.put32(scr + su::kCount, 4);
    r.put32(scr + su::kEntries, ents);
    r.put32(scr + su::kSelection, 2);
    auto entry = [&](int i) { return ents + static_cast<uint32_t>(i) * su::kEntrySize; };
    // 0: a save
    r.str(entry(0) + su::kEntryPath, "BESCES-50006Slot5/Level 1A - Surdana.rsg");
    r.str(entry(0) + su::kEntryCaption, "Surdana");
    const int32_t t[] = {5, 23, 16, 25, 10, 2026};
    for (int k = 0; k < 6; ++k)
        r.put32(entry(0) + su::kEntryTime + 4u * static_cast<uint32_t>(k), static_cast<uint32_t>(t[k]));
    // 1: empty, 2: no space, 3: a save with a Latin-1 caption
    for (int i : {1, 2}) {
        r.put32(entry(i) + su::kEntrySortKey, 0xffffffffu);
        r.put32(entry(i) + su::kEntrySortKey + 4, 0x7fffffffu);
    }
    r.str(entry(1) + su::kEntryCaption, "Empty");
    r.str(entry(2) + su::kEntryCaption, "Insufficient space");
    r.str(entry(3) + su::kEntryPath, "BESCES-50006Slot8/x.rsg");
    r.str(entry(3) + su::kEntryCaption, "B\xe4"
                                        "ckerei");
    const FlatGuestMemory m(r.b.data(), r.b.size());
    SaveReadOptions o;
    o.page = 1;
    o.pageCount = 4;
    o.noSpaceCaption = "Insufficient space";
    SaveSlotsState st;
    CHECK(readSaveSlots(m, scr, o, st));
    CHECK(st.card == CardState::Ready && st.page == 1 && st.pageCount == 4 && st.slots.size() == 4);
    CHECK(st.slots[0].number == 5 && st.slots[3].number == 8);
    CHECK(st.slots[0].state == SlotState::Used && st.slots[0].location == "Surdana");
    CHECK(st.slots[0].file == "Level 1A - Surdana.rsg");
    CHECK((st.slots[0].time == SaveTimestamp{2026, 10, 25, 16, 23, 5}));
    CHECK(st.slots[0].preview == (ImageRef{ImageKind::SavePreview, 5}));
    CHECK(st.slots[1].state == SlotState::Empty && st.slots[1].location.empty());
    CHECK(st.slots[1].preview.kind == ImageKind::None);
    CHECK(st.slots[2].state == SlotState::NoSpace);
    CHECK(st.slots[3].state == SlotState::Used && st.slots[3].location == "B\xc3\xa4"
                                                                          "ckerei");
    CHECK(st.nativeRow == 2);
    // Without the no-space text the slot counts as empty.
    o.noSpaceCaption.clear();
    CHECK(readSaveSlots(m, scr, o, st) && st.slots[2].state == SlotState::Empty);
    // The list not built yet: Reading, four unknown slots of the page.
    r.put32(scr + su::kCount, 0);
    CHECK(readSaveSlots(m, scr, o, st) && st.card == CardState::Reading && st.slots.size() == 4);
    CHECK(st.slots[0].number == 5 && st.slots[0].state == SlotState::Unknown);
    // Not a slot screen.
    r.put32(scr + addr::screen::kId, 0x17);
    CHECK(!readSaveSlots(m, scr, o, st) && st.card == CardState::Error);
    CHECK(!readSaveSlots(m, 0, o, st));
}

void testFormatting() {
    CHECK(cardStateFromAnySave(0) == CardState::Ready && cardStateFromAnySave(1) == CardState::Ready);
    CHECK(cardStateFromAnySave(2) == CardState::NoCard && cardStateFromAnySave(3) == CardState::Unformatted);
    CHECK(cardStateFromAnySave(4) == CardState::Full && cardStateFromAnySave(9) == CardState::Error);
    const SaveTimestamp t{2026, 10, 25, 16, 3, 0};
    CHECK(formatSaveDate(t, DateOrder::DayMonthYear) == "25 Oct 2026");
    CHECK(formatSaveDate(t, DateOrder::MonthDayYear) == "Oct 25, 2026");
    CHECK(formatSaveDate(t, DateOrder::YearMonthDay) == "2026 Oct 25");
    CHECK(formatSaveTime(t, true) == "16:03" && formatSaveTime(t, false) == "4:03 PM");
    CHECK(formatSaveTime({2026, 1, 1, 0, 5, 0}, false) == "12:05 AM");
    CHECK(formatSaveDate(SaveTimestamp{}, DateOrder::DayMonthYear).empty());
    CHECK(formatPlayTime(-1).empty() && formatPlayTime(59) == "0 min" && formatPlayTime(3900) == "1 h 05 min");
    CHECK(newerThan({2026, 10, 25, 16, 3, 0}, {2026, 10, 25, 9, 59, 0}));
    CHECK(!newerThan({2025, 12, 31, 23, 0, 0}, {2026, 1, 1, 0, 0, 0}));
}

// ---- SaveLoadScreen ----

void testLoadFromTitle() {
    SaveLoadScreen scr;
    scr.open(SaveLoadMode::Load, SaveLoadContext::Title);
    const SaveSlotsState st = page();
    SaveLoadFrameOutput o = scr.frame(st, {}, kVp);
    CHECK(scr.focusedSlot() == 1);                        // the native selection
    CHECK(count(o, SaveLoadActionKind::SelectSlot) == 0); // already selected natively
    CHECK(hasText(o.draw, "Load Game") && hasText(o.draw, "Main Menu") && hasText(o.draw, "Surdana"));
    CHECK(findImage(o.draw, ImageKind::SavePreview, 1) != nullptr);
    CHECK(hint(scr.hints(), Prompt::Confirm)->enabled && hint(scr.hints(), Prompt::Confirm)->label == "Load");
    o = scr.frame(st, keys({UiKey::Down}), kVp);
    CHECK(scr.focusedSlot() == 2 && o.sound == UiSound::Move);
    CHECK(find(o, SaveLoadActionKind::SelectSlot) && find(o, SaveLoadActionKind::SelectSlot)->value == 2);
    CHECK(!hint(scr.hints(), Prompt::Confirm)->enabled); // an empty slot cannot be loaded
    o = scr.frame(st, keys({UiKey::Confirm}), kVp);
    CHECK(o.actions.empty() && scr.card() == SaveCard::None);
    o = scr.frame(st, keys({UiKey::Down, UiKey::Confirm}), kVp);
    CHECK(scr.focusedSlot() == 3);
    CHECK(find(o, SaveLoadActionKind::ConfirmLoad) && find(o, SaveLoadActionKind::ConfirmLoad)->value == 3);
    CHECK(count(o, SaveLoadActionKind::SelectSlot) == 1); // the native selection follows before the confirm
    CHECK(o.actions.back().kind == SaveLoadActionKind::ConfirmLoad);
    CHECK(scr.suspended());
    o = scr.frame(st, keys({UiKey::Up, UiKey::Confirm}), kVp); // ignored while the load runs
    CHECK(o.actions.empty() && scr.focusedSlot() == 3);
    scr.reactivate();
    CHECK(!scr.suspended());
    o = scr.frame(st, keys({UiKey::Up}), kVp);
    CHECK(scr.focusedSlot() == 2);
    // Down at the last slot stays.
    o = scr.frame(st, keys({UiKey::Down, UiKey::Down, UiKey::Down, UiKey::Down}), kVp);
    CHECK(scr.focusedSlot() == 4);
}

void testLoadInGameAsks() {
    SaveLoadScreen scr;
    scr.open(SaveLoadMode::Load, SaveLoadContext::Pause);
    SaveSlotsState st = page();
    st.inGame = true;
    scr.frame(st, {}, kVp);
    SaveLoadFrameOutput o = scr.frame(st, keys({UiKey::Confirm}), kVp);
    CHECK(scr.card() == SaveCard::Load && o.actions.empty() && o.sound == UiSound::Confirm);
    CHECK(scr.focus() == (TargetId{TargetKind::CardButton, static_cast<int>(SaveCardButton::Cancel)}));
    CHECK(hasText(o.draw, "Load this game?") && hasText(o.draw, "Paused"));
    CHECK(hint(scr.hints(), Prompt::Back)->label == "Cancel");
    o = scr.frame(st, keys({UiKey::Confirm}), kVp); // Cancel
    CHECK(scr.card() == SaveCard::None && o.actions.empty() && scr.focusedSlot() == 1 && scr.isOpen());
    scr.frame(st, keys({UiKey::Confirm}), kVp);
    o = scr.frame(st, keys({UiKey::Up, UiKey::Confirm}), kVp); // Load
    CHECK(find(o, SaveLoadActionKind::ConfirmLoad) && find(o, SaveLoadActionKind::ConfirmLoad)->value == 1);
    CHECK(scr.card() == SaveCard::None && scr.suspended());
    // Back on a card closes the card only.
    scr.reactivate();
    scr.frame(st, keys({UiKey::Confirm}), kVp);
    o = scr.frame(st, keys({UiKey::Back}), kVp);
    CHECK(scr.card() == SaveCard::None && o.actions.empty() && !o.wantsBack && scr.isOpen());
    // The title asks too when configured.
    SaveLoadConfig cfg;
    cfg.confirmLoadOnTitle = true;
    SaveLoadScreen t(cfg);
    t.open(SaveLoadMode::Load, SaveLoadContext::Title);
    t.frame(page(), {}, kVp);
    t.frame(page(), keys({UiKey::Confirm}), kVp);
    CHECK(t.card() == SaveCard::Load);
}

void testSave() {
    SaveLoadScreen scr;
    scr.open(SaveLoadMode::Save, SaveLoadContext::Pause, 2);
    SaveSlotsState st = page();
    SaveLoadFrameOutput o = scr.frame(st, {}, kVp);
    CHECK(scr.focusedSlot() == 2); // focusSlot
    CHECK(find(o, SaveLoadActionKind::SelectSlot) && find(o, SaveLoadActionKind::SelectSlot)->value == 2);
    CHECK(hasText(o.draw, "Save Game") && hasText(o.draw, "Save here"));
    CHECK(hint(scr.hints(), Prompt::Confirm)->label == "Save");
    o = scr.frame(st, keys({UiKey::Confirm}), kVp); // empty: saves at once (as the native screen)
    CHECK(find(o, SaveLoadActionKind::ConfirmSave) && find(o, SaveLoadActionKind::ConfirmSave)->value == 2);
    CHECK(count(o, SaveLoadActionKind::SelectSlot) == 0 && scr.suspended());
    scr.reactivate();
    o = scr.frame(st, keys({UiKey::Up}), kVp);
    CHECK(hint(scr.hints(), Prompt::Confirm)->label == "Overwrite");
    o = scr.frame(st, keys({UiKey::Confirm}), kVp); // used: the overwrite card, Cancel focused
    CHECK(scr.card() == SaveCard::Overwrite && o.actions.empty());
    CHECK(scr.focus() == (TargetId{TargetKind::CardButton, static_cast<int>(SaveCardButton::Cancel)}));
    CHECK(hasText(o.draw, "Overwrite this save?") && hasText(o.draw, "Overwrite"));
    o = scr.frame(st, keys({UiKey::Up, UiKey::Confirm}), kVp);
    CHECK(find(o, SaveLoadActionKind::ConfirmOverwrite) && find(o, SaveLoadActionKind::ConfirmOverwrite)->value == 1);
    CHECK(count(o, SaveLoadActionKind::SelectSlot) == 0); // focusing slot 1 already selected it natively
    // No space and damaged slots.
    SaveLoadScreen s2;
    s2.open(SaveLoadMode::Save, SaveLoadContext::Pause);
    SaveSlotsState full = page();
    full.slots[1].state = SlotState::NoSpace;
    full.slots[3].state = SlotState::NoSpace;
    full.slots[2].state = SlotState::Corrupt;
    s2.frame(full, {}, kVp);
    o = s2.frame(full, keys({UiKey::Down}), kVp);
    CHECK(s2.focusedSlot() == 2 && !hint(s2.hints(), Prompt::Confirm)->enabled);
    CHECK(hasText(o.draw, "Not enough space"));
    o = s2.frame(full, keys({UiKey::Confirm}), kVp);
    CHECK(count(o, SaveLoadActionKind::ConfirmSave) == 0 && s2.card() == SaveCard::None);
    o = s2.frame(full, keys({UiKey::Down, UiKey::Confirm}), kVp);
    CHECK(s2.card() == SaveCard::Overwrite && hasText(o.draw, "Damaged save"));
    CHECK(!SaveLoadScreen::slotActionable(SaveLoadMode::Load, SlotState::Corrupt));
    CHECK(SaveLoadScreen::slotActionable(SaveLoadMode::Save, SlotState::Corrupt));
    // Asking before an empty-slot save.
    SaveLoadConfig cfg;
    cfg.confirmSave = true;
    SaveLoadScreen s3(cfg);
    s3.open(SaveLoadMode::Save, SaveLoadContext::Pause, 4);
    s3.frame(st, {}, kVp);
    o = s3.frame(st, keys({UiKey::Confirm}), kVp);
    CHECK(s3.card() == SaveCard::Save && o.actions.size() <= 1);
    CHECK(s3.focus() == (TargetId{TargetKind::CardButton, static_cast<int>(SaveCardButton::Primary)}));
    o = s3.frame(st, keys({UiKey::Confirm}), kVp);
    CHECK(find(o, SaveLoadActionKind::ConfirmSave) && find(o, SaveLoadActionKind::ConfirmSave)->value == 4);
}

// A save the mod packs installed now cannot load (docs/reference/modding.md "Saves and pack builds"): the glue marks
// the slot Corrupt with the reason as its note; the Load screen shows it and never confirms that slot.
void testPackRefusal() {
    const std::string note = savePackProblemText(SavePackProblem::DifferentBuild, "Order of the Flame");
    CHECK(note.find("Order of the Flame") != std::string::npos && note.find("different version") != std::string::npos);
    CHECK(savePackProblemText(SavePackProblem::None, "x").empty());
    for (SavePackProblem p : {SavePackProblem::DifferentBuild, SavePackProblem::MissingPack,
                              SavePackProblem::OlderThanPack, SavePackProblem::BadRecord})
        for (const char* language : {"english", "german", "french", "italian", "spanish"}) {
            setMenuLanguage(language);
            const std::string t = savePackProblemText(p, "Pack X");
            CHECK(!t.empty() && t.find("[Missing menu text]") == std::string::npos &&
                  t.find("{0}") == std::string::npos);
            CHECK(p == SavePackProblem::BadRecord || t.find("Pack X") != std::string::npos);
        }
    setMenuLanguage("english");
    SaveLoadScreen scr;
    scr.open(SaveLoadMode::Load, SaveLoadContext::Title);
    SaveSlotsState st = page();
    st.slots[2].state = SlotState::Corrupt;
    st.slots[2].note = note;
    scr.frame(st, {}, kVp);
    SaveLoadFrameOutput o = scr.frame(st, keys({UiKey::Down, UiKey::Down}), kVp);
    CHECK(scr.focusedSlot() == 3 && !hint(scr.hints(), Prompt::Confirm)->enabled);
    bool shown = false;
    for (const DrawCmd& c : o.draw.commands())
        shown = shown ||
                (c.kind == DrawKind::Text && c.text.find("different version of the mod pack") != std::string::npos);
    CHECK(shown && !hasText(o.draw, "This save is damaged and cannot be loaded."));
    CHECK(hasText(o.draw, "Wartok Canyon") && !hasText(o.draw, "Damaged save")); // its location, not "damaged"
    o = scr.frame(st, keys({UiKey::Confirm}), kVp);
    CHECK(count(o, SaveLoadActionKind::ConfirmLoad) == 0 && scr.card() == SaveCard::None);
    // Saving over it is allowed (the save writes a new pack list).
    SaveLoadScreen sv;
    sv.open(SaveLoadMode::Save, SaveLoadContext::Pause, 3);
    sv.frame(st, {}, kVp);
    CHECK(hint(sv.hints(), Prompt::Confirm)->enabled);
}

// The native Load screen (save_menu = native): the rows the glue marks and refuses, the card's short text and the
// game font encoding of it.
void testNativePackMarks() {
    namespace su = addr::saveui;
    Ram r;
    const uint32_t scr = 0x200000, ents = 0x210000;
    r.put32(scr + addr::screen::kId, su::kScreenLoad);
    r.put32(scr + su::kCount, 4);
    r.put32(scr + su::kEntries, ents);
    auto entry = [&](int i) { return ents + static_cast<uint32_t>(i) * su::kEntrySize; };
    r.str(entry(0) + su::kEntryPath, "BESCES-50006Slot1/Level 1A - Surdana.rsg"); // a stock save
    r.str(entry(1) + su::kEntryPath, "BESCES-50006Slot2/OotF 11 - Volcanic.rsg"); // another pack build
    r.str(entry(2) + su::kEntryCaption, "Empty");                                 // no save: never asked
    r.str(entry(3) + su::kEntryPath, "BESCES-50006Slot4/OotF 02 - B\xe4"
                                     "ckerei.rsg"); // same pack build, Latin-1
    std::vector<std::string> asked;
    const auto check = [&](const std::string& path) {
        asked.push_back(path);
        return path.find("Volcanic") != std::string::npos ? SavePackProblem::DifferentBuild : SavePackProblem::None;
    };
    const FlatGuestMemory m(r.b.data(), r.b.size());
    std::vector<NativeSlotMark> marks = nativeRefusedSlots(m, scr, check);
    CHECK(marks.size() == 1 && (marks[0] == NativeSlotMark{1, SavePackProblem::DifferentBuild}));
    CHECK(asked.size() == 3 && asked[0] == "BESCES-50006Slot1/Level 1A - Surdana.rsg");
    CHECK(asked.size() == 3 && asked[2] == "BESCES-50006Slot4/OotF 02 - B\xe4"
                                           "ckerei.rsg"); // the guest bytes
    // Every save refused: three marks in row order; nothing refused: none.
    marks = nativeRefusedSlots(m, scr, [](const std::string&) { return SavePackProblem::MissingPack; });
    CHECK(marks.size() == 3 && marks[0].row == 0 && marks[1].row == 1 && marks[2].row == 3);
    CHECK(nativeRefusedSlots(m, scr, [](const std::string&) { return SavePackProblem::None; }).empty());
    // The Save screen keeps such a save (saving over it is allowed), a list not built yet and other screens too.
    asked.clear();
    r.put32(scr + addr::screen::kId, su::kScreenSave);
    CHECK(nativeRefusedSlots(m, scr, check).empty() && asked.empty());
    r.put32(scr + addr::screen::kId, su::kScreenLoad);
    r.put32(scr + su::kCount, 0);
    CHECK(nativeRefusedSlots(m, scr, check).empty() && asked.empty());
    r.put32(scr + su::kCount, 4);
    r.put32(scr + addr::screen::kId, 0x17);
    CHECK(nativeRefusedSlots(m, scr, check).empty() && nativeRefusedSlots(m, 0, check).empty() && asked.empty());

    // The card text: "Unavailable", then the reason wrapped to the card (7 px a character here).
    const auto measure = [](const std::string& s) { return static_cast<int>(s.size()) * 7; };
    setMenuLanguage("english");
    std::vector<std::string> lines = nativeSlotNoteLines(SavePackProblem::DifferentBuild, measure, 0x9a);
    CHECK(lines.size() == 3 && lines[0] == "Unavailable");
    CHECK(lines.size() == 3 && lines[1] == "Made with another" && lines[2] == "version of a mod pack.");
    for (const std::string& l : lines)
        CHECK(measure(l) <= 0x9a);
    CHECK(nativeSlotNoteLines(SavePackProblem::None, measure, 0x9a).empty());
    CHECK(nativeSlotNoteLines(SavePackProblem::BadRecord, measure, 0x9a, 2).size() == 2);
    // A word wider than the card keeps a line of its own instead of looping or vanishing.
    lines = nativeSlotNoteLines(SavePackProblem::MissingPack, measure, 20, 20);
    CHECK(lines.size() == 9 && lines[1] == "Needs" && lines[8] == "enabled.");
    // Every problem in every language: a text from the catalogue, at most five lines, all of it in the game font.
    for (SavePackProblem p : {SavePackProblem::DifferentBuild, SavePackProblem::MissingPack,
                              SavePackProblem::OlderThanPack, SavePackProblem::BadRecord})
        for (const char* language : {"english", "german", "french", "italian", "spanish"}) {
            setMenuLanguage(language);
            const std::string note = savePackSlotNote(p);
            CHECK(!note.empty() && note.find("[Missing menu text]") == std::string::npos);
            CHECK(note.find("\xe2\x80\x94") == std::string::npos); // no em-dash
            CHECK(note != savePackProblemText(p, "Pack X"));       // the short form
            lines = nativeSlotNoteLines(p, measure, 0x80, 6);      // the glue's width: all of it fits five lines
            CHECK(lines.size() >= 2 && lines.size() <= 5 && lines[0] == menuText("Unavailable"));
            for (const std::string& l : lines)
                CHECK(utf8ToLatin1(l).find('?') == std::string::npos);
        }
    setMenuLanguage("english");
    CHECK(utf8ToLatin1("Ben\xc3\xb6tigt \xc2\xbf") == "Ben\xf6tigt \xbf");
    CHECK(utf8ToLatin1("\xe2\x80\x94 \xc3") == "? ?"); // outside Latin-1, a cut sequence
    CHECK(latin1ToUtf8("B\xe4", 2) == "B\xc3\xa4" && utf8ToLatin1(latin1ToUtf8("B\xe4", 2)) == "B\xe4");
}

void testPages() {
    SaveLoadScreen scr;
    scr.open(SaveLoadMode::Load, SaveLoadContext::Pause);
    SaveSlotsState p0 = page(0, 4);
    scr.frame(p0, {}, kVp);
    SaveLoadFrameOutput o = scr.frame(p0, keys({UiKey::Down, UiKey::Down}), kVp); // slot 3
    CHECK(scr.focusedSlot() == 3);
    CHECK(hasText(o.draw, "Page 1 of 4") && hasText(o.draw, "SLOTS 1 - 4"));
    o = scr.frame(p0, keys({UiKey::Right}), kVp);
    CHECK(find(o, SaveLoadActionKind::ChangePage) && find(o, SaveLoadActionKind::ChangePage)->value == 1);
    CHECK(scr.pendingPage() == 1 && scr.focusedSlot() == 0 && o.sound == UiSound::Page);
    CHECK(target(scr.targets(), TargetKind::SaveSlot, 1) == nullptr); // the list waits for the new page
    CHECK(hasText(o.draw, "Page 2 of 4"));
    o = scr.frame(p0, keys({UiKey::Right, UiKey::Confirm}), kVp); // still the old page: no input on the list
    CHECK(o.actions.empty() && scr.pendingPage() == 1);
    SaveSlotsState reading = page(1, 4);
    reading.card = CardState::Reading;
    o = scr.frame(reading, {}, kVp);
    CHECK(scr.pendingPage() == 1 && hasText(o.draw, "Reading the memory card..."));
    SaveSlotsState p1 = page(1, 4);
    p1.nativeRow = 0;
    o = scr.frame(p1, {}, kVp);
    CHECK(scr.pendingPage() < 0 && scr.focusedSlot() == 7); // the same row on the new page
    CHECK(find(o, SaveLoadActionKind::SelectSlot) && find(o, SaveLoadActionKind::SelectSlot)->value == 7);
    CHECK(hasText(o.draw, "SLOTS 5 - 8"));
    // Wrap backwards with PagePrev from page 1 -> 0, and from 0 -> 3.
    o = scr.frame(p1, keys({UiKey::PagePrev}), kVp);
    CHECK(find(o, SaveLoadActionKind::ChangePage)->value == 0);
    scr.frame(p0, {}, kVp);
    o = scr.frame(p0, keys({UiKey::Left}), kVp);
    CHECK(find(o, SaveLoadActionKind::ChangePage)->value == 3);
    // A page that never arrives is given up.
    SaveLoadConfig cfg;
    cfg.pageWaitFrames = 3;
    SaveLoadScreen t(cfg);
    t.open(SaveLoadMode::Load, SaveLoadContext::Pause);
    t.frame(p0, {}, kVp);
    t.frame(p0, keys({UiKey::PageNext}), kVp);
    for (int i = 0; i < 5; ++i)
        t.frame(p0, {}, kVp);
    CHECK(t.pendingPage() < 0 && t.focusedSlot() > 0);
    // One page: no page actions, no page hint.
    SaveLoadScreen one;
    one.open(SaveLoadMode::Load, SaveLoadContext::Pause);
    one.frame(page(), {}, kVp);
    o = one.frame(page(), keys({UiKey::Right, UiKey::PageNext}), kVp);
    CHECK(count(o, SaveLoadActionKind::ChangePage) == 0 && hint(one.hints(), Prompt::PageNext) == nullptr);
}

// Load Game with the quicksave listed (issue 6): one more page after the manual ones, holding slot 33 alone.
SaveSlotsState quickPage(int pages = 4) {
    SaveSlotsState st;
    st.page = pages;
    st.pageCount = pages + 1;
    st.quickPage = pages;
    st.quickSlot = 33;
    st.slots = {used(33, "Surdana"), empty(34), empty(35), empty(36)};
    st.nativeRow = 0;
    return st;
}

void testQuickPage() {
    SaveLoadScreen scr;
    scr.open(SaveLoadMode::Load, SaveLoadContext::Pause);
    SaveSlotsState p0 = page(0, 4);
    p0.pageCount = 5;
    p0.quickPage = 4;
    scr.frame(p0, {}, kVp);
    SaveLoadFrameOutput o = scr.frame(p0, keys({UiKey::Down, UiKey::Down}), kVp); // row 3
    CHECK(hasText(o.draw, "Page 1 of 5"));
    o = scr.frame(p0, keys({UiKey::Left}), kVp); // wraps onto the quicksave page
    CHECK(find(o, SaveLoadActionKind::ChangePage) && find(o, SaveLoadActionKind::ChangePage)->value == 4);
    SaveSlotsState q = quickPage();
    o = scr.frame(q, {}, kVp);
    CHECK(scr.pendingPage() < 0 && scr.focusedSlot() == 33); // its one slot, whatever row was focused before
    CHECK(hasText(o.draw, "Page 5 of 5") && hasText(o.draw, "QUICKSAVE"));
    CHECK(!hasText(o.draw, "SLOTS 33 - 36") && !hasText(o.draw, "SLOT 34"));
    CHECK(target(scr.targets(), TargetKind::SaveSlot, 33) != nullptr);
    CHECK(target(scr.targets(), TargetKind::SaveSlot, 34) == nullptr);
    o = scr.frame(q, keys({UiKey::Down, UiKey::Down}), kVp); // nowhere to go
    CHECK(scr.focusedSlot() == 33);
    q.inGame = true;
    o = scr.frame(q, keys({UiKey::Confirm}), kVp); // in game: the load asks first, naming the quicksave
    bool named = false;
    for (const DrawCmd& c : o.draw.commands())
        named = named || (c.kind == DrawKind::Text && c.text.find("lost. Quicksave:") != std::string::npos);
    CHECK(scr.card() == SaveCard::Load && named);
    o = scr.frame(q, keys({UiKey::Up, UiKey::Confirm}), kVp); // Load
    CHECK(find(o, SaveLoadActionKind::ConfirmLoad) && find(o, SaveLoadActionKind::ConfirmLoad)->value == 33);
    // Next from the quicksave page wraps to the first manual page.
    SaveLoadScreen n;
    n.open(SaveLoadMode::Load, SaveLoadContext::Pause);
    n.frame(q, {}, kVp);
    o = n.frame(q, keys({UiKey::PageNext}), kVp);
    CHECK(find(o, SaveLoadActionKind::ChangePage) && find(o, SaveLoadActionKind::ChangePage)->value == 0);
    // A manual slot keeps its number in the load question.
    CHECK(q.slotName(33) == "Quicksave" && page(1, 4).slotName(5) == "Slot 5" && !page(0, 4).isQuickSlot(33));
    CHECK(q.firstNumberOf(4) == 33 && q.firstNumberOf(1) == 5 && q.onQuickPage() && !p0.onQuickPage());
}

void testBackAndStates() {
    SaveLoadScreen scr;
    scr.open(SaveLoadMode::Load, SaveLoadContext::Pause);
    scr.frame(page(), {}, kVp);
    SaveLoadFrameOutput o = scr.frame(page(), keys({UiKey::Back}), kVp);
    CHECK(o.wantsBack && find(o, SaveLoadActionKind::Back) && !scr.isOpen());
    // Level change: Save only, Back reads "Skip".
    scr.open(SaveLoadMode::Load, SaveLoadContext::LevelChange);
    o = scr.frame(page(), {}, kVp);
    CHECK(scr.mode() == SaveLoadMode::Save && hint(scr.hints(), Prompt::Back)->label == "Skip");
    CHECK(hasText(o.draw, "Level complete"));
    // No memory card: a message, no slots, Back still works.
    SaveSlotsState none;
    none.card = CardState::NoCard;
    scr.open(SaveLoadMode::Save, SaveLoadContext::Pause);
    o = scr.frame(none, keys({UiKey::Confirm, UiKey::Down}), kVp);
    CHECK(hasText(o.draw, "No memory card") && o.actions.empty() && scr.focusedSlot() == 0);
    CHECK(target(scr.targets(), TargetKind::SaveSlot, 1) == nullptr);
    o = scr.frame(none, keys({UiKey::Close}), kVp);
    CHECK(o.wantsBack);
    SaveSlotsState unf;
    unf.card = CardState::Unformatted;
    scr.open(SaveLoadMode::Save, SaveLoadContext::Pause);
    CHECK(hasText(scr.frame(unf, {}, kVp).draw, "Memory card not formatted"));
    SaveSlotsState err;
    err.card = CardState::Error;
    err.message = "The save could not be written.";
    CHECK(hasText(scr.frame(err, {}, kVp).draw, "The save could not be written."));
    // Busy (a native box or the Saving screen): input waits, the picture stays.
    SaveSlotsState busy = page();
    busy.busy = true;
    scr.open(SaveLoadMode::Save, SaveLoadContext::Pause);
    scr.frame(busy, {}, kVp);
    o = scr.frame(busy, keys({UiKey::Down, UiKey::Confirm, UiKey::Back}), kVp);
    CHECK(o.actions.empty() && scr.isOpen() && scr.focusedSlot() == 1 && hasText(o.draw, "Surdana"));
    // A message line from the glue.
    SaveSlotsState msg = page();
    msg.message = "Loading failed.";
    scr.open(SaveLoadMode::Load, SaveLoadContext::Pause);
    CHECK(hasText(scr.frame(msg, {}, kVp).draw, "Loading failed."));
    // Full card in Save mode: every empty slot has no space.
    SaveSlotsState full;
    full.card = CardState::Full;
    full.slots = {empty(1, SlotState::NoSpace), empty(2, SlotState::NoSpace), empty(3, SlotState::NoSpace),
                  empty(4, SlotState::NoSpace)};
    scr.open(SaveLoadMode::Save, SaveLoadContext::Pause);
    scr.frame(full, {}, kVp);
    o = scr.frame(full, keys({UiKey::Confirm}), kVp);
    CHECK(o.actions.empty() && !hint(scr.hints(), Prompt::Confirm)->enabled);
}

void testMouse() {
    SaveLoadScreen scr;
    scr.open(SaveLoadMode::Save, SaveLoadContext::Pause);
    const SaveSlotsState st = page(0, 2);
    scr.frame(st, {}, kVp);
    const HitTarget* t4 = target(scr.targets(), TargetKind::SaveSlot, 4);
    CHECK(t4 != nullptr);
    SaveLoadFrameOutput o = scr.frame(st, pointer(t4->rect.cx(), t4->rect.cy()), kVp);
    CHECK(scr.focusedSlot() == 4 && find(o, SaveLoadActionKind::SelectSlot)->value == 4);
    o = scr.frame(st, pointer(t4->rect.cx(), t4->rect.cy(), true), kVp);
    CHECK(find(o, SaveLoadActionKind::ConfirmSave) && find(o, SaveLoadActionKind::ConfirmSave)->value == 4);
    scr.reactivate();
    const HitTarget* next = target(scr.targets(), TargetKind::PageStep, 1);
    CHECK(next && !next->navigable);
    o = scr.frame(st, pointer(next->rect.cx(), next->rect.cy(), true), kVp);
    CHECK(find(o, SaveLoadActionKind::ChangePage) && find(o, SaveLoadActionKind::ChangePage)->value == 1);
    UiInput rc;
    rc.rightClick = true;
    scr.frame(page(1, 2), {}, kVp);
    o = scr.frame(page(1, 2), rc, kVp);
    CHECK(o.wantsBack);
    // A click on the card's primary button confirms.
    SaveLoadScreen c;
    c.open(SaveLoadMode::Save, SaveLoadContext::Pause);
    c.frame(st, {}, kVp);
    c.frame(st, keys({UiKey::Confirm}), kVp); // slot 1 is used: the card
    const HitTarget* b = target(c.targets(), TargetKind::CardButton, 0);
    CHECK(b != nullptr);
    o = c.frame(st, pointer(b->rect.cx(), b->rect.cy(), true), kVp);
    CHECK(find(o, SaveLoadActionKind::ConfirmOverwrite) != nullptr);
}

void testSaveLoadAspects() {
    for (const Viewport& vp : kAspects) {
        SaveLoadScreen scr;
        scr.open(SaveLoadMode::Load, SaveLoadContext::Pause);
        const SaveLoadFrameOutput o = scr.frame(page(0, 4), {}, vp);
        const Rect view{vp.x, vp.y, vp.w, vp.h};
        const LayoutFrame lf = computeFrame(vp);
        const Rect list = lf.map(design::saveload::listPanel()), prev = lf.map(design::saveload::previewPanel());
        CHECK(inside(list, view) && inside(prev, view) && !overlaps(list, prev));
        for (const HitTarget& t : scr.targets()) {
            CHECK(inside(t.rect, view));
            if (t.id.kind == TargetKind::SaveSlot)
                CHECK(inside(t.rect, list));
        }
        for (int i = 0; i < 3; ++i)
            CHECK(!overlaps(lf.map(design::saveload::slotCard(i)), lf.map(design::saveload::slotCard(i + 1))));
        CHECK(inside(lf.map(design::saveload::previewImage()), prev));
        // The preview of the focused slot fills the preview image.
        const DrawCmd* img = nullptr;
        for (const DrawCmd& c : o.draw.commands())
            if (c.kind == DrawKind::Image && c.image.kind == ImageKind::SavePreview && c.image.index == 1 &&
                c.rect.w > lf.px(600))
                img = &c;
        CHECK(img && inside(img->rect, prev));
        CHECK(std::fabs(img->rect.w / img->rect.h - 16.0f / 9.0f) < 0.05f);
    }
}

void testQueue() {
    SaveLoadActionQueue q;
    const uint32_t a = q.push({0, SaveLoadActionKind::SelectSlot, 1});
    CHECK(q.push({0, SaveLoadActionKind::SelectSlot, 3}) == a && q.size() == 1);
    q.push({0, SaveLoadActionKind::ConfirmLoad, 3});
    q.push({0, SaveLoadActionKind::SelectSlot, 2});
    CHECK(q.size() == 3);
    CHECK(q.pop()->value == 3 && q.pop()->kind == SaveLoadActionKind::ConfirmLoad && q.pop()->value == 2);
    CHECK(!q.pop());
    TitleActionQueue tq;
    tq.push({0, TitleActionKind::NewGame});
    CHECK(tq.size() == 1 && tq.pop()->kind == TitleActionKind::NewGame && !tq.pop());
}

// ---- TitleScreen ----

TitleState titleState(bool withContinue = true) {
    TitleState st;
    if (withContinue) {
        st.continueSlot = 6;
        st.continueLocation = "Surdana";
        st.continueTime = {2026, 10, 25, 16, 23, 0};
    }
    st.options.valid = true;
    st.options.set(PauseOption::MasterVolume, 50);
    st.options.set(PauseOption::MusicVolume, 80);
    st.options.set(PauseOption::Subtitles, 1);
    st.options.set(PauseOption::Stereo, 1);
    st.options.set(PauseOption::Scheme, 0);
    st.options.set(PauseOption::Vibration, 1);
    st.options.set(PauseOption::ReversePitch, 0);
    return st;
}

bool titleFocused(const TitleScreen& s, TitleRow r) {
    return s.focus() == TargetId{TargetKind::TitleRow, static_cast<int>(r)};
}

void testTitleUpdateNotice() {
    TitleScreen screen;
    screen.open();
    TitleState state = titleState();
    auto frame = screen.frame(state, {}, kVp);
    CHECK(!hasText(frame.draw, "View changes"));

    state.updateVersion = "v0.1.32";
    frame = screen.frame(state, {}, kVp);
    CHECK(hasText(frame.draw, "Update available (v0.1.32)"));
    CHECK(hasText(frame.draw, "View changes") && hasText(frame.draw, "Dismiss"));
    CHECK(titleFocused(screen, TitleRow::Continue));

    UiInput gamepad = keys({UiKey::Right, UiKey::Confirm});
    gamepad.device = InputDevice::Gamepad;
    frame = screen.frame(state, gamepad, kVp);
    CHECK(frame.updateAction == TitleUpdateAction::ViewChanges && frame.actions.empty());
    frame = screen.frame(state, gamepad, kVp);
    CHECK(frame.updateAction == TitleUpdateAction::Dismiss && frame.actions.empty());

    // The host clears the offer after dismissal. Focus falls back to a normal title row.
    state.updateVersion.clear();
    frame = screen.frame(state, {}, kVp);
    CHECK(!hasText(frame.draw, "Dismiss") && titleFocused(screen, TitleRow::Continue));

    state.updateVersion = "v0.1.33";
    for (const Viewport& view : kAspects) {
        frame = screen.frame(state, {}, view);
        for (const HitTarget& target : screen.targets()) {
            if (target.id.kind != TargetKind::TitleUpdate ||
                target.id.index != static_cast<int>(TitleUpdateAction::Dismiss))
                continue;
            const Rect button = target.rect;
            CHECK(inside(button, {view.x, view.y, view.w, view.h}));
            frame = screen.frame(state, pointer(button.cx(), button.cy(), true), view);
            break;
        }
        CHECK(frame.updateAction == TitleUpdateAction::Dismiss);
    }

    screen.close();
    screen.open();
    state.offerGames = true;
    frame = screen.frame(state, {}, kVp);
    CHECK(screen.page() == TitlePage::GameChoice && !hasText(frame.draw, "View changes"));
}

void testTitleDownloadAndRebuild() {
    TitleScreen screen;
    screen.open();
    TitleState state = titleState();
    state.updateVersion = "v0.1.32";
    auto frame = screen.frame(state, {}, kVp);
    CHECK(!hasText(frame.draw, "Download and rebuild"));

    state.updateInstall = TitleUpdateInstall::Available;
    frame = screen.frame(state, keys({UiKey::Down, UiKey::Down}), kVp);
    CHECK(hasText(frame.draw, "Download and rebuild"));
    CHECK(titleFocused(screen, TitleRow::NewGame));
    UiInput gamepad = keys({UiKey::Right, UiKey::Confirm});
    gamepad.device = InputDevice::Gamepad;
    frame = screen.frame(state, gamepad, kVp);
    CHECK(frame.updateAction == TitleUpdateAction::DownloadAndRebuild);

    const auto download = std::find_if(screen.targets().begin(), screen.targets().end(), [](const HitTarget& target) {
        return target.id == TargetId{TargetKind::TitleUpdate, static_cast<int>(TitleUpdateAction::DownloadAndRebuild)};
    });
    CHECK(download != screen.targets().end());
    if (download == screen.targets().end())
        return;
    const UiInput click = pointer(download->rect.cx(), download->rect.cy(), true);
    frame = screen.frame(state, click, kVp);
    CHECK(frame.updateAction == TitleUpdateAction::DownloadAndRebuild && frame.actions.empty());

    state.updateInstall = TitleUpdateInstall::Downloading;
    frame = screen.frame(state, click, kVp);
    CHECK(!frame.updateAction && hasText(frame.draw, "Downloading update..."));

    state.updateInstall = TitleUpdateInstall::Failed;
    frame = screen.frame(state, click, kVp);
    CHECK(hasText(frame.draw, "Could not start the update. Try again."));
    CHECK(frame.updateAction == TitleUpdateAction::DownloadAndRebuild);
}

void testTitleRows() {
    TitleScreen scr;
    scr.open();
    TitleState st = titleState();
    TitleFrameOutput o = scr.frame(st, {}, kVp);
    CHECK(scr.rows(st).size() == 7 && scr.rows(st).front() == TitleRow::Continue);
    CHECK(titleFocused(scr, TitleRow::Continue));
    CHECK(hasText(o.draw, "Continue") && hasText(o.draw, "Load Game") && hasText(o.draw, "PC Settings"));
    CHECK(hasText(o.draw, "Your newest save: Surdana, 25 Oct 2026 16:23."));
    CHECK(!hasText(o.draw, "Quicksave: Surdana") && !hasText(o.draw, "Quicksave: Surdana, 25 Oct 2026 16:23."));
    // Issue 10: Continue on the quicksave says so, on the row and in its description, and still loads slot 33.
    {
        TitleScreen qs;
        qs.open();
        TitleState q = titleState();
        q.continueSlot = 33;
        q.continueQuick = true;
        TitleFrameOutput qo = qs.frame(q, {}, kVp);
        const DrawCmd* label = nullptr;
        const DrawCmd* detail = nullptr;
        for (const DrawCmd& cmd : qo.draw.commands()) {
            if (cmd.kind == DrawKind::Text && cmd.text == "Continue")
                label = &cmd;
            if (cmd.kind == DrawKind::Text && cmd.text == "Quicksave: Surdana")
                detail = &cmd;
        }
        CHECK(label && detail && label->rect.bottom() <= detail->rect.y);
        CHECK(hasText(qo.draw, "Quicksave: Surdana, 25 Oct 2026 16:23."));
        qo = qs.frame(q, keys({UiKey::Confirm}), kVp);
        CHECK(!qo.actions.empty() && qo.actions.front().kind == TitleActionKind::Continue &&
              qo.actions.front().value == 33);
    }
    // No save: no Continue, Load Game disabled, focus on New Game.
    TitleScreen t2;
    t2.open();
    TitleState none = titleState(false);
    none.canLoad = false;
    o = t2.frame(none, {}, kVp);
    CHECK(t2.rows(none).size() == 6 && titleFocused(t2, TitleRow::NewGame));
    CHECK(hasText(o.draw, "Unavailable") == false); // centred buttons carry no "Unavailable" tag
    o = t2.frame(none, keys({UiKey::Up}), kVp);
    CHECK(titleFocused(t2, TitleRow::NewGame)); // the disabled Load Game is skipped
    // Quit hidden without title_quit, PC Settings by config.
    TitleConfig cfg;
    cfg.showPcSettings = false;
    TitleScreen t3(cfg);
    t3.open();
    none.canQuit = false;
    t3.frame(none, {}, kVp);
    CHECK(t3.rows(none).size() == 4);
}

// The Modern game card is black behind its list whichever campaign is focused, Order of the Flame included (as The
// Ancients' Gates has no picture there); only the classic game choice draws a campaign's own background.
void testTitleModernGameCardNoBackground() {
    TitleState st = titleState();
    st.offerGames = true;
    st.games = {{"d2", "Drakan", "The disc.", {}},
                {"ootf", "Drakan: Order of the Flame", "A long description.", {ImageKind::LevelPreview, 5}}};
    st.games[1].background = {ImageKind::LevelPreview, 92};
    st.game = 1;
    TitleScreen scr;
    scr.open();
    TitleFrameOutput o = scr.frame(st, {}, kVp);
    CHECK(scr.page() == TitlePage::GameChoice && hasText(o.draw, "Choose your game"));
    CHECK(scr.focus() == (TargetId{TargetKind::CardButton, static_cast<int>(TitleRow::GameOotf)})); // focused
    CHECK(findImage(o.draw, ImageKind::LevelPreview, 92) == nullptr);
    TitleState classic = st;
    classic.classicGameChoice = true;
    TitleScreen cls;
    cls.open();
    o = cls.frame(classic, {}, kVp);
    CHECK(findImage(o.draw, ImageKind::LevelPreview, 92) != nullptr); // the classic list keeps its background
}

// The game's own (native) title menu is in use: the game list is plain text in the original menus' style (no panels,
// covers or descriptions), Back keeps the current game, and nothing but the list is ever drawn or pressable.
void testTitleClassicGameChoice() {
    TitleState st = titleState();
    st.offerGames = true;
    st.classicGameChoice = true;
    st.games = {{"d2", "Drakan", "The disc.", {}},
                {"ootf", "Drakan: Order of the Flame", "A long description.", {ImageKind::LevelPreview, 5}},
                {"test-valley", "The Test Valley", "", {}}};
    st.game = 1;
    TitleScreen scr;
    scr.open();
    TitleFrameOutput o = scr.frame(st, {}, kVp);
    CHECK(scr.page() == TitlePage::GameChoice && hasText(o.draw, "Choose your game"));
    CHECK(hasText(o.draw, "The Test Valley") && hasText(o.draw, "Drakan"));
    CHECK(!hasText(o.draw, "A long description.") && !hasText(o.draw, "Playing")); // no card extras
    CHECK(!hasText(o.draw, "Continue") && !hasText(o.draw, "Load Game"));          // no modern main column
    CHECK(findImage(o.draw, ImageKind::LevelPreview, 5) == nullptr);               // no cover
    CHECK(scr.focus() == (TargetId{TargetKind::CardButton, static_cast<int>(TitleRow::GameOotf)})); // the current game
    // Black (the native art is hidden by the host) until a game has a background picture: the focused game's own.
    CHECK(findImage(o.draw, ImageKind::LevelPreview, 91) == nullptr);
    st.games[2].background = {ImageKind::LevelPreview, 91};
    st.games[1].background = {ImageKind::LevelPreview, 92};
    TitleScreen bg;
    bg.open();
    o = bg.frame(st, {}, kVp); // focus: the current game (1)
    CHECK(findImage(o.draw, ImageKind::LevelPreview, 92) != nullptr &&
          findImage(o.draw, ImageKind::LevelPreview, 91) == nullptr);
    o = bg.frame(st, keys({UiKey::Down}), kVp);
    CHECK(findImage(o.draw, ImageKind::LevelPreview, 91) != nullptr &&
          findImage(o.draw, ImageKind::LevelPreview, 92) == nullptr);
    st.games[2].background = {};
    st.games[1].background = {};
    // Up / Down move with the Move sound; Confirm picks (the host then restores the native title).
    o = scr.frame(st, keys({UiKey::Down}), kVp);
    CHECK(o.sound == UiSound::Move && o.actions.empty());
    CHECK(scr.focus() == (TargetId{TargetKind::CardButton, static_cast<int>(TitleRow::GameDrakan) + 2}));
    o = scr.frame(st, keys({UiKey::Confirm}), kVp);
    CHECK(o.actions.size() == 1 && o.actions[0].kind == TitleActionKind::SelectGame && o.actions[0].value == 2);
    CHECK(o.sound == UiSound::Confirm && scr.page() == TitlePage::Main);
    // Until the selection completes the screen is opaque and ignores input.
    o = scr.frame(st, keys({UiKey::Confirm, UiKey::Back}), kVp);
    CHECK(o.actions.empty() && o.draw.size() == 1 && scr.targets().empty());
    CHECK(o.draw.commands().front().kind == DrawKind::Rect && o.draw.commands().front().color == rgba(0, 0, 0, 255));
    // Back keeps the game the menu runs for.
    TitleScreen bk;
    bk.open();
    bk.frame(st, {}, kVp);
    o = bk.frame(st, keys({UiKey::Back}), kVp);
    CHECK(o.actions.size() == 1 && o.actions[0].kind == TitleActionKind::SelectGame && o.actions[0].value == 1);
    CHECK(o.sound == UiSound::Back);
    // Elapsed time alone cannot expose the underlying title while the choice is in flight.
    {
        TitleState hs = st;
        hs.games[0].background = {ImageKind::LevelPreview, 90};
        hs.games[1].background = {ImageKind::LevelPreview, 92};
        hs.now = 10.0;
        TitleScreen hold;
        hold.open();
        o = hold.frame(hs, {}, kVp); // focus: the current game (1)
        CHECK(findImage(o.draw, ImageKind::LevelPreview, 92) != nullptr);
        o = hold.frame(hs, keys({UiKey::Up}), kVp); // the disc game
        CHECK(findImage(o.draw, ImageKind::LevelPreview, 90) != nullptr &&
              findImage(o.draw, ImageKind::LevelPreview, 92) == nullptr);
        CHECK(hasText(o.draw, "Choose your game"));
        o = hold.frame(hs, keys({UiKey::Confirm}), kVp);
        CHECK(o.actions.size() == 1 && o.actions[0].kind == TitleActionKind::SelectGame && o.actions[0].value == 0);
        hs.now = 50.0;
        o = hold.frame(hs, {}, kVp);
        CHECK(o.draw.size() == 1 && findImage(o.draw, ImageKind::LevelPreview, 90) == nullptr);
        CHECK(!hasText(o.draw, "Choose your game"));
        ++hs.gameChoiceResult;
        hs.game = 0;
        o = hold.frame(hs, {}, kVp);
        CHECK(o.draw.size() == 0);
    }
    // A mouse click on a row picks it.
    TitleScreen mk;
    mk.open();
    mk.frame(st, {}, kVp);
    const Rect r = mk.targets()[2].rect; // the third row
    UiInput click;
    click.pointerValid = true;
    click.pointerX = r.x + r.w * 0.5f;
    click.pointerY = r.y + r.h * 0.5f;
    click.pointerMoved = true;
    click.leftClick = true;
    o = mk.frame(st, click, kVp);
    CHECK(o.actions.size() == 1 && o.actions[0].value == 2);
}

// Switch Campaigns: a main page row (only with several games and the config on) that opens the Choose your game card
// again; picking a game goes through the same SelectGame action as at start-up.
void testTitleSwitchCampaigns() {
    TitleState st = titleState();
    st.game = 1;
    TitleConfig on;
    on.showSwitchCampaigns = true;
    TitleScreen off; // config off: no row
    off.open();
    off.frame(st, {}, kVp);
    const std::vector<TitleRow> offRows = off.rows(st);
    CHECK(std::find(offRows.begin(), offRows.end(), TitleRow::SwitchCampaigns) == offRows.end());
    TitleState single = st;
    single.games.resize(1);
    TitleScreen one(on); // one game: no row
    one.open();
    one.frame(single, {}, kVp);
    const std::vector<TitleRow> oneRows = one.rows(single);
    CHECK(std::find(oneRows.begin(), oneRows.end(), TitleRow::SwitchCampaigns) == oneRows.end());
    st.offerGames = true;
    st.skipInitialGameChoice = true;
    TitleScreen scr(on);
    scr.open();
    TitleFrameOutput o = scr.frame(st, {}, kVp);
    CHECK(scr.page() == TitlePage::Main && hasText(o.draw, "Switch Campaigns"));
    const std::vector<TitleRow> rs = scr.rows(st);
    CHECK(!rs.empty() && rs.back() == TitleRow::Quit && rs[rs.size() - 2] == TitleRow::SwitchCampaigns);
    while (!titleFocused(scr, TitleRow::SwitchCampaigns))
        scr.frame(st, keys({UiKey::Down}), kVp);
    o = scr.frame(st, keys({UiKey::Confirm}), kVp);
    CHECK(scr.page() == TitlePage::GameChoice && o.actions.empty() && hasText(o.draw, "Choose your game"));
    CHECK(scr.focus() == (TargetId{TargetKind::CardButton, static_cast<int>(TitleRow::GameOotf)})); // the current game
    o = scr.frame(st, keys({UiKey::Up, UiKey::Confirm}), kVp);
    CHECK(scr.page() == TitlePage::Main && o.actions.size() == 1);
    CHECK(o.actions[0].kind == TitleActionKind::SelectGame && o.actions[0].value == 0);
    ++st.gameChoiceResult;
    st.game = 0;
    // Esc on the card keeps the game and returns to the main page.
    while (!titleFocused(scr, TitleRow::SwitchCampaigns))
        scr.frame(st, keys({UiKey::Down}), kVp);
    scr.frame(st, keys({UiKey::Confirm}), kVp);
    o = scr.frame(st, keys({UiKey::Back}), kVp);
    CHECK(scr.page() == TitlePage::Main && o.actions.empty());
    // The Original style's button: hit rect inside the viewport, drawn with the label.
    const OriginalBar bar{true, true, true};
    const Rect r = bar.buttonRect(OriginalEntry::Campaigns, kVp);
    CHECK(r.w > 0 && r.x >= 0 && r.right() <= kVp.w);
    CHECK(hasText(bar.draw(kVp, ScreenConfig{}), "Switch Campaigns"));
    // forceGameChoice opens the card although the game is pinned (offerGames false).
    TitleState forced = st;
    forced.forceGameChoice = true;
    forced.classicGameChoice = true;
    TitleScreen fc;
    fc.open();
    fc.frame(forced, {}, kVp);
    CHECK(fc.page() == TitlePage::GameChoice);
}

void testOriginalShortcuts() {
    using E = OriginalEntry;
    for (const Viewport& vp : kAspects) {
        OriginalBar pause;
        pause.pause = true;
        pause.gamepad = true;
        const Rect pc = pause.buttonRect(E::PcMenu, vp);
        CHECK(pc.y > vp.y + vp.h * 0.77f && pc.bottom() < vp.y + vp.h);
        CHECK(pause.hitTest(pc.cx(), pc.cy(), vp) == E::PcMenu);
        CHECK(hasText(pause.draw(vp, {}), "PC Menu") && !hasText(pause.draw(vp, {}), "Multiplayer"));
        const OriginalBar pad{true, true, true, true};
        const DrawList buttons = pad.draw(vp, {});
        for (const Prompt prompt : {Prompt::PagePrev, Prompt::PageNext, Prompt::Campaigns, Prompt::Secondary})
            CHECK(findImage(buttons, ImageKind::Prompt, static_cast<uint32_t>(prompt)) != nullptr);
        for (const OriginalBar& bar : {OriginalBar{true, true, true}, OriginalBar{true, true, false},
                                       OriginalBar{false, true, false}, OriginalBar{}}) {
            const Rect band{vp.x, vp.y + vp.h * 0.7f, vp.w, vp.h * 0.18f};
            std::vector<Rect> drawn;
            for (E e : {E::Coop, E::Multiplayer, E::Campaigns, E::PcMenu}) {
                const Rect r = bar.buttonRect(e, vp);
                const bool shown = e == E::Coop          ? bar.coop
                                   : e == E::Multiplayer ? bar.multiplayer
                                   : e == E::Campaigns   ? bar.campaigns
                                                         : true;
                CHECK(shown == !r.empty());
                if (!shown)
                    continue;
                CHECK(inside(r, band) && bar.hitTest(r.cx(), r.cy(), vp) == e);
                for (const Rect& other : drawn)
                    CHECK(!overlaps(r, other));
                drawn.push_back(r);
            }
            CHECK(bar.hitTest(vp.x + vp.w / 2, vp.y + vp.h / 2, vp) == E::None);
            const DrawList d = bar.draw(vp, {});
            CHECK(hasText(d, "PC Menu") && hasText(d, "Co-op") == bar.coop);
            CHECK(hasText(d, "Multiplayer") == bar.multiplayer && hasText(d, "Switch Campaigns") == bar.campaigns);
        }
    }
    TitleConfig cfg;
    cfg.screen.original = true;
    cfg.showMultiplayer = cfg.showCoop = cfg.showSwitchCampaigns = cfg.showIssueReporting = true;
    TitleState st = titleState();
    st.classicGameChoice = true;
    st.offerGames = true;
    for (const E e : {E::Coop, E::Multiplayer}) {
        st.originalEntry = e;
        TitleScreen s(cfg);
        s.open();
        auto o = s.frame(st, {}, kVp);
        CHECK(s.page() == TitlePage::Multiplayer && !hasText(o.draw, "New Game"));
        CHECK(s.multiplayer().scope() == (e == E::Coop ? mp::MpScope::Coop : mp::MpScope::Versus));
        o = s.frame(st, keys({UiKey::Back}), kVp);
        CHECK(o.actions.size() == 1 && o.actions[0].kind == TitleActionKind::ReturnToOriginal);
        CHECK(s.frame(st, {}, kVp).draw.size() == 0 && s.targets().empty() && s.hints().empty());
    }
    st.originalEntry = E::PcMenu;
    TitleScreen s(cfg);
    s.open();
    auto o = s.frame(st, {}, kVp);
    CHECK(s.page() == TitlePage::Main && titleFocused(s, TitleRow::Continue) && hasText(o.draw, "PC Menu"));
    CHECK(hasText(o.draw, "Report an Issue") && hasText(o.draw, "Switch Campaigns") && !hasText(o.draw, "Load Game"));
    // A resting pointer over a different button must not light a second fire.
    UiInput idle = pointer(kVp.w * 0.5f, kVp.h * 0.5f);
    idle.pointerMoved = false;
    o = s.frame(st, idle, kVp);
    int lit = 0;
    for (const auto& cmd : o.draw.commands())
        if (cmd.kind == DrawKind::Panel && cmd.panel == PanelStyle::PlateFocus)
            ++lit;
    CHECK(lit == 1 && titleFocused(s, TitleRow::Continue));
    o = s.frame(st, keys({UiKey::Confirm}), kVp);
    CHECK(o.actions.size() == 1 && o.actions[0].kind == TitleActionKind::Continue && o.actions[0].value == 6);
    s.reactivate();
    s.frame(st, keys({UiKey::Down, UiKey::Confirm}), kVp);
    CHECK(s.page() == TitlePage::Multiplayer && s.multiplayer().scope() == mp::MpScope::Coop);
    o = s.frame(st, keys({UiKey::Back}), kVp);
    CHECK(o.actions.empty() && s.page() == TitlePage::Main && titleFocused(s, TitleRow::NewGameCoop));
    o = s.frame(st, keys({UiKey::Down, UiKey::Down, UiKey::Confirm}), kVp);
    CHECK(o.actions.size() == 1 && o.actions[0].kind == TitleActionKind::OpenPcSettings);
    s.reactivate();
    o = s.frame(st, keys({UiKey::Back}), kVp);
    CHECK(o.actions.size() == 1 && o.actions[0].kind == TitleActionKind::ReturnToOriginal);
    s.open();
    st.multiplayer.mode = mp::GameMode::Coop;
    st.multiplayer.conn = mp::Conn::Connected;
    s.resumeMultiplayer(st.multiplayer);
    s.frame(st, {}, kVp);
    CHECK(s.page() == TitlePage::Multiplayer && s.multiplayer().page() == mp::MpPage::Lobby);
    CHECK(s.multiplayer().scope() == mp::MpScope::Coop);
    st.multiplayer.conn = mp::Conn::Rejected;
    o = s.frame(st, {}, kVp);
    CHECK(!o.mpActions.empty() && o.mpActions.front().kind == mp::MpActionKind::Leave);
    CHECK(s.multiplayer().page() == mp::MpPage::Join);
    s.open();
    st.newMods = {"A new pack"};
    o = s.frame(st, {}, kVp);
    CHECK(s.page() == TitlePage::ModsNotice && hasText(o.draw, "New mod pack found"));
    o = s.frame(st, keys({UiKey::Back}), kVp);
    CHECK(s.page() == TitlePage::Main && hasText(o.draw, "PC Menu"));
}

void testTitleTouchCampaignPreview() {
    TitleState st = titleState();
    st.offerGames = true;
    st.games[0].cover = {ImageKind::LevelPreview, 90};
    st.games[1].cover = {ImageKind::LevelPreview, 92};
    st.games[1].description = "The first campaign.";
    TitleConfig cfg;
    cfg.tapToPreviewCampaigns = true;
    TitleScreen scr(cfg);
    scr.open();
    auto out = scr.frame(st, {}, kVp);
    CHECK(findImage(out.draw, ImageKind::LevelPreview, 90) != nullptr);
    const Rect row = scr.targets()[1].rect;
    out = scr.frame(st, pointer(row.cx(), row.cy(), true), kVp);
    CHECK(out.actions.empty() && scr.page() == TitlePage::GameChoice);
    CHECK(hasText(out.draw, "The first campaign.") && hasText(out.draw, "Play"));
    CHECK(findImage(out.draw, ImageKind::LevelPreview, 92) != nullptr);
    const Rect play = scr.targets()[2].rect;
    out = scr.frame(st, pointer(play.cx(), play.cy(), true), kVp);
    CHECK(out.actions.size() == 1 && out.actions[0].kind == TitleActionKind::SelectGame && out.actions[0].value == 1);
}

// Game choice (drakan_game): the card opens first when a campaign pack is installed, and again after Back on the main
// page.
void testTitleGameChoice() {
    TitleState st = titleState();
    TitleScreen plain; // no campaign: no card, nothing changes
    plain.open();
    plain.frame(st, {}, kVp);
    CHECK(plain.page() == TitlePage::Main);
    st.offerGames = true;
    st.game = 0;
    TitleScreen scr;
    scr.open();
    TitleFrameOutput o = scr.frame(st, {}, kVp);
    CHECK(scr.page() == TitlePage::GameChoice && hasText(o.draw, "Choose your game"));
    CHECK(hasText(o.draw, "Drakan: Order of the Flame"));
    CHECK(scr.focus() == (TargetId{TargetKind::CardButton, static_cast<int>(TitleRow::GameDrakan)}));
    o = scr.frame(st, keys({UiKey::Down, UiKey::Confirm, UiKey::Confirm}), kVp);
    CHECK(scr.page() == TitlePage::Main && o.actions.size() == 1);
    CHECK(o.actions[0].kind == TitleActionKind::SelectGame && o.actions[0].value == 1);
    CHECK(!scr.suspended()); // choosing a game does not leave the menu
    st.now += 60;
    o = scr.frame(st, keys({UiKey::Confirm, UiKey::Back}), kVp);
    CHECK(o.actions.empty() && o.draw.size() == 1 && scr.targets().empty());
    CHECK(o.draw.commands().front().kind == DrawKind::Rect && o.draw.commands().front().color == rgba(0, 0, 0, 255));
    st.game = 1;
    ++st.gameChoiceResult;
    o = scr.frame(st, {}, kVp);
    CHECK(scr.page() == TitlePage::Main && hasText(o.draw, "Drakan: Order of the Flame"));
    // No text plaque over the art: a campaign's own picture replaces the title art in the renderer.
    CHECK(!hasText(o.draw, "DRAKAN"));
    // Back on the main page reopens the card with the current game focused; Back on the card keeps the game.
    o = scr.frame(st, keys({UiKey::Back}), kVp);
    CHECK(scr.page() == TitlePage::GameChoice);
    CHECK(scr.focus() == (TargetId{TargetKind::CardButton, static_cast<int>(TitleRow::GameOotf)}) ||
          scr.focus().kind == TargetKind::CardButton);
    o = scr.frame(st, keys({UiKey::Back}), kVp);
    CHECK(scr.page() == TitlePage::Main && o.actions.empty());
    // A new visit asks again.
    scr.open();
    scr.frame(st, {}, kVp);
    CHECK(scr.page() == TitlePage::GameChoice);
    CHECK(scr.focus() == (TargetId{TargetKind::CardButton, static_cast<int>(TitleRow::GameOotf)}));

    // Custom campaigns (packs with campaign = "<id>"): one row per game, the focused game's cover and description.
    TitleState cs = titleState();
    cs.offerGames = true;
    cs.games = {{"d2", "Drakan", "The disc.", {}},
                {"ootf", "Drakan: Order of the Flame", "", {}},
                {"test-valley", "The Test Valley", "Two levels.", {ImageKind::LevelPreview, 77}}};
    TitleScreen cc;
    cc.open();
    o = cc.frame(cs, {}, kVp);
    CHECK(cc.page() == TitlePage::GameChoice && hasText(o.draw, "The Test Valley") && hasText(o.draw, "The disc."));
    CHECK(hasText(o.draw, "Playing"));                                    // the current game is marked
    o = cc.frame(cs, keys({UiKey::Down, UiKey::Down, UiKey::Down}), kVp); // the last row stops the focus
    CHECK(cc.focus() == (TargetId{TargetKind::CardButton, static_cast<int>(TitleRow::GameDrakan) + 2}));
    CHECK(hasText(o.draw, "Two levels.") && findImage(o.draw, ImageKind::LevelPreview, 77) != nullptr);
    o = cc.frame(cs, keys({UiKey::Confirm}), kVp);
    CHECK(cc.page() == TitlePage::Main && o.actions.size() == 1);
    CHECK(o.actions[0].kind == TitleActionKind::SelectGame && o.actions[0].value == 2);
    ++cs.gameChoiceResult;
    cs.gameChoiceAccepted = false;
    o = cc.frame(cs, {}, kVp);
    CHECK(cc.page() == TitlePage::GameChoice && hasText(o.draw, "Choose your game"));
    o = cc.frame(cs, keys({UiKey::Down, UiKey::Down, UiKey::Confirm}), kVp);
    CHECK(o.actions.size() == 1 && o.actions[0].value == 2);
    ++cs.gameChoiceResult;
    cs.gameChoiceAccepted = true;
    cs.game = 2;
    o = cc.frame(cs, {}, kVp);
    CHECK(hasText(o.draw, "The Test Valley")); // the footer names the game the menu runs for
    // The host rebuilt the screen after the switch (a campaign skin): no card by itself on that visit.
    TitleScreen rb;
    rb.open();
    rb.skipGameChoice();
    rb.frame(cs, {}, kVp);
    CHECK(rb.page() == TitlePage::Main);
    // A long list scrolls: ten games, the focus on the last one keeps it visible.
    for (int i = 0; i < 7; ++i)
        cs.games.push_back({"c" + std::to_string(i), "Campaign " + std::to_string(i), "", {}});
    cs.game = 9;
    TitleScreen lc;
    lc.open();
    o = lc.frame(cs, {}, kVp);
    CHECK(hasText(o.draw, "Campaign 6") && !hasText(o.draw, "Drakan") && hasText(o.draw, "More above"));
}

void testTitleActions() {
    TitleState st = titleState();
    auto first = [&](std::initializer_list<UiKey> k) {
        TitleScreen scr;
        scr.open();
        scr.frame(st, {}, kVp);
        TitleFrameOutput o = scr.frame(st, keys(k), kVp);
        CHECK(scr.suspended());
        return o.actions.empty() ? TitleAction{0, TitleActionKind::LoadGame, -1} : o.actions.front();
    };
    TitleAction a = first({UiKey::Confirm});
    CHECK(a.kind == TitleActionKind::Continue && a.value == 6);
    CHECK(first({UiKey::Down, UiKey::Confirm}).kind == TitleActionKind::LoadGame);
    CHECK(first({UiKey::Down, UiKey::Down, UiKey::Confirm}).kind == TitleActionKind::NewGame);
    CHECK(first({UiKey::Down, UiKey::Down, UiKey::Down, UiKey::Down, UiKey::Confirm}).kind == TitleActionKind::Credits);
    CHECK(first({UiKey::Down, UiKey::Down, UiKey::Down, UiKey::Down, UiKey::Down, UiKey::Confirm}).kind ==
          TitleActionKind::OpenPcSettings);
    // Suspended until reactivate().
    TitleScreen scr;
    scr.open();
    scr.frame(st, {}, kVp);
    scr.frame(st, keys({UiKey::Down, UiKey::Confirm}), kVp);
    TitleFrameOutput o = scr.frame(st, keys({UiKey::Down, UiKey::Confirm}), kVp);
    CHECK(o.actions.empty() && titleFocused(scr, TitleRow::LoadGame));
    scr.reactivate();
    o = scr.frame(st, keys({UiKey::Down}), kVp);
    CHECK(titleFocused(scr, TitleRow::NewGame) && o.sound == UiSound::Move);
    // Quit card: Cancel focused, Back returns to Quit; Quit to Desktop.
    TitleScreen q;
    q.open();
    q.frame(st, {}, kVp);
    q.frame(st, keys({UiKey::Up}), kVp); // Continue is the first row: Up stays (no wrap)
    CHECK(titleFocused(q, TitleRow::Continue));
    for (int i = 0; i < 6; ++i)
        q.frame(st, keys({UiKey::Down}), kVp);
    CHECK(titleFocused(q, TitleRow::Quit));
    o = q.frame(st, keys({UiKey::Confirm}), kVp);
    CHECK(q.page() == TitlePage::QuitConfirm && o.actions.empty() && hasText(o.draw, "Quit the game?"));
    CHECK(q.focus() == (TargetId{TargetKind::CardButton, static_cast<int>(TitleRow::Cancel)}));
    o = q.frame(st, keys({UiKey::Back}), kVp);
    CHECK(q.page() == TitlePage::Main && titleFocused(q, TitleRow::Quit));
    q.frame(st, keys({UiKey::Confirm}), kVp);
    o = q.frame(st, keys({UiKey::Up, UiKey::Confirm}), kVp);
    CHECK(!o.actions.empty() && o.actions.front().kind == TitleActionKind::QuitToDesktop);
    // Mouse: hover focuses, click activates.
    TitleScreen m;
    m.open();
    m.frame(st, {}, kVp);
    const HitTarget* ng = target(m.targets(), TargetKind::TitleRow, static_cast<int>(TitleRow::NewGame));
    CHECK(ng != nullptr);
    m.frame(st, pointer(ng->rect.cx(), ng->rect.cy()), kVp);
    CHECK(titleFocused(m, TitleRow::NewGame));
    o = m.frame(st, pointer(ng->rect.cx(), ng->rect.cy(), true), kVp);
    CHECK(!o.actions.empty() && o.actions.front().kind == TitleActionKind::NewGame);
}

void testTitleOptions() {
    TitleState st = titleState();
    TitleScreen scr;
    scr.open();
    scr.frame(st, {}, kVp);
    TitleFrameOutput o = scr.frame(st, keys({UiKey::Down, UiKey::Down, UiKey::Down, UiKey::Confirm}), kVp);
    CHECK(scr.page() == TitlePage::Options && scr.options().page() == PausePage::Options);
    CHECK(o.optionActions.size() == 1 && o.optionActions[0].kind == PauseActionKind::EnterPage &&
          o.optionActions[0].value == static_cast<int32_t>(PausePage::Options));
    CHECK(o.actions.empty() && hasText(o.draw, "Options") && hasText(o.draw, "Main Menu"));
    CHECK(!hasText(o.draw, "LOCATION")); // no status strip
    // The menu column is centred.
    const HitTarget* ctl = nullptr;
    for (const HitTarget& t : scr.targets())
        if (t.id.kind == TargetKind::MenuRow && t.id.index == static_cast<int>(PauseRow::Controller))
            ctl = &t;
    CHECK(ctl && std::fabs(ctl->rect.cx() - kVp.w * 0.5f) < 2.0f);
    // Audio: Enter, a value, Leave.
    o = scr.frame(st, keys({UiKey::Down, UiKey::Confirm}), kVp);
    CHECK(scr.options().page() == PausePage::Audio && o.optionActions.size() == 1 &&
          o.optionActions[0].kind == PauseActionKind::EnterPage);
    CHECK(hasText(o.draw, "Main Menu  /  Options"));
    o = scr.frame(st, keys({UiKey::Left}), kVp);
    CHECK(o.optionActions.size() == 1 && o.optionActions[0].kind == PauseActionKind::SetMasterVolume &&
          o.optionActions[0].value == 45);
    o = scr.frame(st, keys({UiKey::Back}), kVp);
    CHECK(o.optionActions.size() == 1 && o.optionActions[0].kind == PauseActionKind::LeavePage &&
          o.optionActions[0].value == static_cast<int32_t>(PausePage::Audio));
    CHECK(scr.page() == TitlePage::Options);
    // Back on Options: Leave Options, the main menu again with Options focused, drawn the same frame.
    o = scr.frame(st, keys({UiKey::Back}), kVp);
    CHECK(scr.page() == TitlePage::Main && titleFocused(scr, TitleRow::Options));
    CHECK(o.optionActions.size() == 1 && o.optionActions[0].kind == PauseActionKind::LeavePage &&
          o.optionActions[0].value == static_cast<int32_t>(PausePage::Options));
    CHECK(hasText(o.draw, "New Game"));
    // PC Settings inside Options suspends until reactivate().
    scr.frame(st, keys({UiKey::Confirm}), kVp);
    o = scr.frame(st, keys({UiKey::Down, UiKey::Down, UiKey::Confirm}), kVp);
    CHECK(o.optionActions.size() == 1 && o.optionActions[0].kind == PauseActionKind::OpenPcSettings);
    CHECK(scr.suspended());
    scr.reactivate();
    CHECK(!scr.suspended() && scr.page() == TitlePage::Options);
    // The Back row of the Options page also leaves.
    o = scr.frame(st, keys({UiKey::Down, UiKey::Down, UiKey::Confirm}), kVp);
    CHECK(scr.page() == TitlePage::Main && o.optionActions.back().kind == PauseActionKind::LeavePage);
}

void testTitleLayout() {
    for (const Viewport& vp : kAspects) {
        TitleScreen scr;
        scr.open();
        TitleState st = titleState();
        st.backdrop = {ImageKind::TitleArt, 0};
        const TitleFrameOutput o = scr.frame(st, {}, vp);
        const Rect view{vp.x, vp.y, vp.w, vp.h};
        const float cx = vp.x + vp.w * 0.5f;
        for (const HitTarget& t : scr.targets()) {
            CHECK(inside(t.rect, view));
            if (t.id.kind == TargetKind::TitleRow)
                CHECK(std::fabs(t.rect.cx() - cx) < 2.0f);
        }
        // The art first, over the whole viewport.
        const DrawCmd& c0 = o.draw.commands().front();
        CHECK(c0.kind == DrawKind::Image && c0.image.kind == ImageKind::TitleArt && c0.rect == view);
    }
    // Without a backdrop the native art shows through: no full-screen backdrop panel on the main page.
    TitleScreen scr;
    scr.open();
    const TitleFrameOutput o = scr.frame(titleState(), {}, kVp);
    for (const DrawCmd& c : o.draw.commands())
        CHECK(!(c.kind == DrawKind::Panel && c.panel == PanelStyle::Backdrop));
}

// TitleConfig::pcSettingsPages: PC Settings (main row and Options > PC Settings / Key Bindings) open the modern pages.
void testTitlePcSettings() {
    test::SettingsWorld w;
    TitleConfig cfg;
    cfg.pcSettingsPages = true;
    TitleState st = titleState();
    // Without a schema the row still asks for the overlay.
    {
        TitleScreen scr(cfg);
        scr.open();
        scr.frame(st, {}, kVp);
        for (int i = 0; i < 5; ++i)
            scr.frame(st, keys({UiKey::Down}), kVp);
        TitleFrameOutput o = scr.frame(st, keys({UiKey::Confirm}), kVp);
        CHECK(!o.actions.empty() && o.actions.front().kind == TitleActionKind::OpenPcSettings);
    }
    st.pcSettings = &w.schema;
    TitleScreen scr(cfg);
    scr.open();
    scr.frame(st, {}, kVp);
    for (int i = 0; i < 5; ++i)
        scr.frame(st, keys({UiKey::Down}), kVp);
    CHECK(titleFocused(scr, TitleRow::PcSettings));
    TitleFrameOutput o = scr.frame(st, keys({UiKey::Confirm}), kVp);
    CHECK(o.actions.empty() && scr.page() == TitlePage::PcSettings && scr.pcSettingsOpen());
    CHECK(o.sound == UiSound::Confirm && hasText(o.draw, "Display") && !hasText(o.draw, "New Game"));
    CHECK(!scr.suspended() && scr.pcSettings().view() == SettingsView::Landing);
    // Into Display, change the first toggle-able row: the edit arrives as a SettingsAction.
    o = scr.frame(st, keys({UiKey::Confirm}), kVp);
    CHECK(scr.pcSettings().view() == SettingsView::Page);
    bool changed = false;
    for (int i = 0; i < 12 && !changed; ++i) {
        o = scr.frame(st, keys({UiKey::Right}), kVp);
        changed = !o.settings.empty();
        if (!changed)
            scr.frame(st, keys({UiKey::Down}), kVp);
    }
    CHECK(changed && o.settings.front().kind == SettingsActionKind::Change);
    // Back twice: the landing page, then the main menu with PC Settings focused, drawn the same frame.
    o = scr.frame(st, keys({UiKey::Back}), kVp);
    while (scr.pcSettings().card() != SettingsCard::None) // a keep card for a display change: revert
        o = scr.frame(st, keys({UiKey::Back}), kVp);
    if (scr.pcSettings().view() != SettingsView::Landing)
        o = scr.frame(st, keys({UiKey::Back}), kVp);
    CHECK(scr.pcSettings().view() == SettingsView::Landing);
    o = scr.frame(st, keys({UiKey::Back}), kVp);
    CHECK(scr.page() == TitlePage::Main && titleFocused(scr, TitleRow::PcSettings) && hasText(o.draw, "New Game"));
    CHECK(!scr.pcSettingsOpen());
    // The schema goes away while the pages are open: back to the menu.
    scr.frame(st, keys({UiKey::Confirm}), kVp);
    CHECK(scr.page() == TitlePage::PcSettings);
    TitleState noSchema = st;
    noSchema.pcSettings = nullptr;
    scr.frame(noSchema, {}, kVp);
    CHECK(scr.page() == TitlePage::Main);
    // Options > PC Settings: the pages inside the embedded Options page.
    TitleScreen opt(cfg);
    opt.open();
    opt.frame(st, {}, kVp);
    opt.frame(st, keys({UiKey::Down, UiKey::Down, UiKey::Down, UiKey::Confirm}), kVp);
    CHECK(opt.page() == TitlePage::Options);
    o = opt.frame(st, keys({UiKey::Down, UiKey::Down, UiKey::Confirm}), kVp);
    CHECK(o.optionActions.empty() && opt.pcSettingsOpen() && opt.page() == TitlePage::Options);
    CHECK(&opt.pcSettings() == &const_cast<PauseScreen&>(opt.options()).pcSettings());
    o = opt.frame(st, keys({UiKey::Back}), kVp);
    CHECK(!opt.pcSettingsOpen() && opt.page() == TitlePage::Options);
}

// New mod packs card (settings/ModDiscovery.h): opens first, before the game card; three answers and Esc.
void testTitleModsNotice() {
    TitleState st = titleState();
    st.newMods = {"Order of the Flame Levels"};
    st.newModCampaigns = 1;
    st.offerGames = true;
    {
        TitleScreen scr;
        scr.open();
        TitleFrameOutput o = scr.frame(st, {}, kVp);
        CHECK(scr.page() == TitlePage::ModsNotice && hasText(o.draw, "New mod pack found"));
        CHECK(hasText(o.draw, "In the mods folder: Order of the Flame Levels."));
        CHECK(hasText(o.draw, "Enable and restart") && hasText(o.draw, "Open Mods menu") &&
              hasText(o.draw, "Keep them off") && hasText(o.draw, "Later"));
        CHECK(scr.focus() == (TargetId{TargetKind::CardButton, static_cast<int>(TitleRow::ModsEnable)}));
        // The hint row stays off the art's copyright lines: right of the second line, or raised beside the first.
        for (const char* lang : {"english", "french", "spanish", "italian", "german"}) {
            setMenuLanguage(lang);
            TitleScreen langScr;
            langScr.open();
            const TitleFrameOutput lo = langScr.frame(st, {}, kVp);
            int prompts = 0;
            for (const DrawCmd& c : lo.draw.commands())
                if (c.kind == DrawKind::Image && c.image.kind == ImageKind::Prompt) {
                    ++prompts;
                    CHECK(c.rect.x >= design::title::kCopyrightLine2Right ||
                          (c.rect.bottom() <= 1006 && c.rect.x >= design::title::kCopyrightLine1Right));
                }
            CHECK(prompts == 2);
        }
        setMenuLanguage("english");
        o = scr.frame(st, keys({UiKey::Confirm}), kVp);
        CHECK(o.actions.size() == 1 && o.actions[0].kind == TitleActionKind::ModsEnable && scr.suspended());
        CHECK(scr.page() == TitlePage::Main);
    }
    {
        TitleScreen scr; // Keep them off: then the game card, as without the notice
        scr.open();
        scr.frame(st, {}, kVp);
        TitleFrameOutput o = scr.frame(st, keys({UiKey::Down, UiKey::Down, UiKey::Confirm}), kVp);
        CHECK(o.actions.size() == 1 && o.actions[0].kind == TitleActionKind::ModsKeepOff && !scr.suspended());
        st.newMods.clear(); // the host stops passing them once answered
        scr.frame(st, {}, kVp);
        CHECK(scr.page() == TitlePage::GameChoice);
        st.newMods = {"Order of the Flame Levels"};
    }
    {
        TitleScreen scr; // Esc: closed for this visit, no action (asked again next start)
        scr.open();
        scr.frame(st, {}, kVp);
        TitleFrameOutput o = scr.frame(st, keys({UiKey::Back}), kVp);
        CHECK(o.actions.empty());
        o = scr.frame(st, {}, kVp);
        CHECK(scr.page() == TitlePage::GameChoice); // not the notice again
        scr.frame(st, keys({UiKey::Back}), kVp);
        CHECK(scr.page() == TitlePage::Main);
        CHECK(!hasText(scr.frame(st, {}, kVp).draw, "Keep them off"));
    }
    {
        TitleScreen scr; // Open Mods menu without the modern pages: the host opens the overlay
        scr.open();
        scr.frame(st, {}, kVp);
        TitleFrameOutput o = scr.frame(st, keys({UiKey::Down, UiKey::Confirm}), kVp);
        CHECK(o.actions.size() == 1 && o.actions[0].kind == TitleActionKind::OpenMods && o.actions[0].value == 0);
        CHECK(!scr.suspended());
    }
    {
        test::SettingsWorld w;
        TitleConfig cfg;
        cfg.pcSettingsPages = true;
        TitleScreen scr(cfg); // with them: the title's own PC Settings pages; the schema follows next frame
        scr.open();
        scr.frame(st, {}, kVp);
        TitleFrameOutput o = scr.frame(st, keys({UiKey::Down, UiKey::Confirm}), kVp);
        CHECK(o.actions.size() == 1 && o.actions[0].kind == TitleActionKind::OpenMods && o.actions[0].value == 1);
        CHECK(scr.page() == TitlePage::PcSettings && scr.pcSettingsOpen() && o.draw.size() > 0);
        st.pcSettings = &w.schema;
        scr.frame(st, {}, kVp);
        CHECK(scr.page() == TitlePage::PcSettings);
        st.pcSettings = nullptr;
    }
    {
        TitleScreen scr; // several packs, and the line about a hidden game choice on the main page
        TitleState many = titleState();
        many.newMods = {"A", "B"};
        scr.open();
        TitleFrameOutput o = scr.frame(many, {}, kVp);
        CHECK(hasText(o.draw, "New mod packs found") && hasText(o.draw, "2 new packs in the mods folder: A, B."));
        TitleState note = titleState();
        note.gameChoiceNote = "Choose your game is not shown.";
        TitleScreen plain;
        plain.open();
        CHECK(hasText(plain.frame(note, {}, kVp).draw, "Choose your game is not shown."));
        note.modsNote = "Cannot read x.zip.";
        const TitleFrameOutput both = plain.frame(note, {}, kVp);
        CHECK(hasText(both.draw, "Choose your game is not shown.") && hasText(both.draw, "Cannot read x.zip."));
        note.missingModsNote = "Missing: y.";
        const TitleFrameOutput three = plain.frame(note, {}, kVp);
        CHECK(hasText(three.draw, "Choose your game is not shown.") && hasText(three.draw, "Cannot read x.zip.") &&
              hasText(three.draw, "Missing: y."));
        {
            TitleState lost = titleState();
            TitleScreen lostScr;
            lostScr.open();
            CHECK(!hasText(lostScr.frame(lost, {}, kVp).draw, "The host ended the match"));
            lost.connectionNote = "The host ended the match";
            CHECK(hasText(lostScr.frame(lost, {}, kVp).draw, "The host ended the match"));
            lost.connectionNote = "Connection to the server lost";
            lost.modsNote = "Cannot read x.zip.";
            const TitleFrameOutput lo = lostScr.frame(lost, {}, kVp);
            CHECK(hasText(lo.draw, "Connection to the server lost") && hasText(lo.draw, "Cannot read x.zip."));
        }
        note.gameChoiceNote.clear();
        CHECK(hasText(plain.frame(note, {}, kVp).draw, "Cannot read x.zip."));
        note.modsNote.clear();
        CHECK(hasText(plain.frame(note, {}, kVp).draw, "Missing: y."));
        {
            // Three long notes share the plate's seven lines: each keeps two or three and ends in "...", none is
            // dropped.
            TitleState longNotes = titleState();
            std::string words;
            for (int i = 0; i < 60; ++i)
                words += "word ";
            longNotes.gameChoiceNote = "A " + words;
            longNotes.modsNote = "B " + words;
            longNotes.missingModsNote = "C " + words;
            TitleScreen longScr;
            longScr.open();
            const TitleFrameOutput lo = longScr.frame(longNotes, {}, kVp);
            int noteLines = 0, cut = 0;
            for (const DrawCmd& c : lo.draw.commands())
                if (c.kind == DrawKind::Text && c.text.find("word") != std::string::npos) {
                    ++noteLines;
                    cut += c.text.size() >= 3 && c.text.compare(c.text.size() - 3, 3, "...") == 0 ? 1 : 0;
                }
            CHECK(noteLines == design::title::kNoteLinesMax && cut == 3);
            longNotes.missingModsNote = "Short.";
            const TitleFrameOutput o2 = longScr.frame(longNotes, {}, kVp);
            CHECK(hasText(o2.draw, "Short."));
        }
        // The three notes of the in-game check (wrong disc profile, unreadable zip, missing pack) are not cut in any
        // language; German needs seven lines (issue 2 follow-up).
        for (const char* lang : {"english", "french", "spanish", "italian", "german"}) {
            setMenuLanguage(lang);
            TitleState real = titleState();
            real.gameChoiceNote = menuFormat("{0} is enabled but was not loaded, so its campaign is not offered.",
                                             {"Test Disc Campaign"});
            real.modsNote = menuFormat("A pack in the mods folder could not be read: {0}.", {"test-zip.zip"});
            real.missingModsNote = menuFormat("A mod pack enabled in mods.ini is missing: {0}.", {"missing-pack"});
            TitleScreen langScr;
            langScr.open();
            const TitleFrameOutput lo = langScr.frame(real, {}, kVp);
            int cut = 0, lines = 0;
            for (const DrawCmd& c : lo.draw.commands())
                if (c.kind == DrawKind::Text && c.rect.right() <= 460 && c.rect.bottom() <= 256) {
                    ++lines;
                    cut += c.text.size() >= 3 && c.text.compare(c.text.size() - 3, 3, "...") == 0 ? 1 : 0;
                }
            CHECK(lines >= 3 && cut == 0);
        }
        setMenuLanguage("english");
        // The plate stays in the top left sky: clear of the logo and the campaign plaque (x >= 460 at the top), the
        // menu column and the art's copyright lines at the bottom (design y >= 960 at 16:9).
        for (int lines = 1; lines <= design::title::kNoteLinesMax; ++lines) {
            const Rect r = design::title::notePlate(lines);
            CHECK(r.x >= 0 && r.right() <= 460 && r.y >= 0 && r.bottom() <= 256); // above Rynn's hair
            CHECK(r.right() <= design::title::menuPanel(6).x);
        }
        CHECK(design::title::noteLine(design::title::kNoteLinesMax - 1).bottom() <=
              design::title::notePlate(design::title::kNoteLinesMax).bottom());
    }
    static_assert(static_cast<int>(TitleRow::ModsEnable) > static_cast<int>(TitleRow::GameDrakan) + 100);
}

// PauseScreen embedded with rootPage = Options (as the title uses it), without TitleScreen.
void testPauseRootPage() {
    PauseConfig cfg;
    cfg.hostPages = true;
    cfg.rootPage = PausePage::Options;
    cfg.statusPanel = false;
    PauseScreen scr(cfg);
    scr.open();
    const Snapshot s;
    PauseState ps;
    PauseFrameOutput o = scr.frame(s, ps, {}, kVp);
    CHECK(scr.page() == PausePage::Options && o.actions.empty());
    CHECK(scr.focus() == (TargetId{TargetKind::MenuRow, static_cast<int>(PauseRow::Controller)}));
    CHECK(hint(scr.hints(), Prompt::Back)->label == "Back");
    o = scr.frame(s, ps, keys({UiKey::Back}), kVp);
    CHECK(o.wantsBack && !o.wantsResume && o.actions.empty() && !scr.isOpen());
    // The normal pause still resumes from its root.
    PauseScreen normal;
    normal.open();
    normal.frame(s, ps, {}, kVp);
    o = normal.frame(s, ps, keys({UiKey::Back}), kVp);
    CHECK(o.wantsResume && !o.wantsBack);
}

} // namespace

// Loading / saving feedback: the confirm shows its progress card in the same frame; the glue's own load (Continue)
// shows it from the first frame; reactivate() (the load or save did not happen) brings the list back. Sounds: the
// confirm clicks, Back and a card's Cancel use the back sound.
void testProgressFeedback() {
    SaveLoadScreen scr;
    scr.open(SaveLoadMode::Load, SaveLoadContext::Title);
    const SaveSlotsState st = page();
    scr.frame(st, {}, kVp);
    SaveLoadFrameOutput o = scr.frame(st, keys({UiKey::Confirm}), kVp);
    CHECK(find(o, SaveLoadActionKind::ConfirmLoad) && o.sound == UiSound::Confirm);
    CHECK(scr.progress() == SaveProgress::Loading && hasText(o.draw, "Loading...") &&
          hasText(o.draw, "Slot 1: Surdana."));
    o = scr.frame(st, keys({UiKey::Down, UiKey::Confirm}), kVp); // no input while it runs
    CHECK(o.actions.empty() && hasText(o.draw, "Loading..."));
    scr.reactivate();
    o = scr.frame(st, {}, kVp);
    CHECK(scr.progress() == SaveProgress::None && !hasText(o.draw, "Loading..."));
    // Continue: the glue names the slot it loads.
    SaveLoadScreen c;
    c.open(SaveLoadMode::Load, SaveLoadContext::Title);
    SaveSlotsState reading;
    reading.card = CardState::Reading;
    reading.loadingSlot = 6;
    o = c.frame(reading, {}, kVp);
    CHECK(c.progress() == SaveProgress::Loading && hasText(o.draw, "Loading...") && hasText(o.draw, "Slot 6."));
    // Saving into an empty slot.
    SaveLoadScreen sv;
    sv.open(SaveLoadMode::Save, SaveLoadContext::Pause);
    sv.frame(st, {}, kVp);
    o = sv.frame(st, keys({UiKey::Down, UiKey::Confirm}), kVp);
    CHECK(find(o, SaveLoadActionKind::ConfirmSave) && sv.progress() == SaveProgress::Saving &&
          hasText(o.draw, "Saving..."));
    // Back sounds.
    SaveLoadScreen b;
    b.open(SaveLoadMode::Save, SaveLoadContext::Pause);
    b.frame(st, {}, kVp);
    o = b.frame(st, keys({UiKey::Confirm}), kVp); // a used slot: the overwrite card
    CHECK(b.card() == SaveCard::Overwrite && o.sound == UiSound::Confirm);
    o = b.frame(st, keys({UiKey::Back}), kVp);
    CHECK(b.card() == SaveCard::None && o.sound == UiSound::Back);
    o = b.frame(st, keys({UiKey::Back}), kVp);
    CHECK(o.wantsBack && o.sound == UiSound::Back);
}

void testTitleContinueFeedback() {
    TitleState st = titleState();
    TitleScreen scr;
    scr.open();
    scr.frame(st, {}, kVp);
    TitleFrameOutput o = scr.frame(st, keys({UiKey::Confirm}), kVp);
    CHECK(!o.actions.empty() && o.actions.front().kind == TitleActionKind::Continue);
    CHECK(scr.loading() && hasText(o.draw, "Loading...") && o.sound == UiSound::Confirm);
    o = scr.frame(st, keys({UiKey::Down, UiKey::Confirm}), kVp);
    CHECK(o.actions.empty() && hasText(o.draw, "Loading...")); // no input while it runs
    scr.reactivate();
    o = scr.frame(st, {}, kVp);
    CHECK(!scr.loading() && !hasText(o.draw, "Loading..."));
    // Load Game: no loading card (the Load screen opens).
    o = scr.frame(st, keys({UiKey::Down, UiKey::Confirm}), kVp);
    CHECK(!scr.loading() && !hasText(o.draw, "Loading..."));
}

int main() {
    for (int operation : {1, 2}) {
        SaveLoadScreen scr;
        scr.open(operation == 1 ? SaveLoadMode::Save : SaveLoadMode::Load, SaveLoadContext::Pause);
        SaveSlotsState st;
        st.quickOperation = operation;
        st.busy = true;
        const auto out = scr.frame(st, keys({UiKey::Confirm}), kVp);
        CHECK(out.actions.empty());
        CHECK(hasText(out.draw, operation == 1 ? "Quick saving..." : "Quick loading..."));
        CHECK(!hasText(out.draw, "Save Game") && !hasText(out.draw, "Load Game"));
    }
    testReader();
    testFormatting();
    testLoadFromTitle();
    testLoadInGameAsks();
    testSave();
    testPages();
    testQuickPage();
    testPackRefusal();
    testNativePackMarks();
    testBackAndStates();
    testMouse();
    testSaveLoadAspects();
    testQueue();
    testTitleUpdateNotice();
    testTitleDownloadAndRebuild();
    testTitleRows();
    testTitleActions();
    testTitleGameChoice();
    testTitleSwitchCampaigns();
    testOriginalShortcuts();
    testTitleTouchCampaignPreview();
    testTitleClassicGameChoice();
    testTitleModernGameCardNoBackground();
    testTitleOptions();
    testTitleLayout();
    testTitlePcSettings();
    testTitleModsNotice();
    testPauseRootPage();
    testProgressFeedback();
    testTitleContinueFeedback();
    std::printf("%d checks, %d failed\n", g_checks, g_fail);
    return g_fail ? 1 : 0;
}
