#include <Geode/Geode.hpp>
#include <Geode/modify/EditorUI.hpp>
#include <Geode/utils/web.hpp>
#include <Geode/utils/async.hpp>
#include <algorithm>
#include <cmath>
#include <random>
#include <set>

using namespace geode::prelude;

namespace {
    constexpr float CELL = 30.f;
    constexpr size_t MAX_SLOTS = 600;
    enum Side { Top, Bottom, Left, Right, Fill, SideCount };
    char const* NAMES[] = {"top", "bottom", "left", "right", "fill"};

    // One piece of decoration, relative to the block it belongs to
    struct Piece { int id; float dx, dy, rot; bool fx, fy; int color, z, order; };
    using Module = std::vector<Piece>;          // everything on one side of one block
    struct Style { std::vector<Module> sides[SideCount]; };
    struct Slot { CCPoint pos; int side; };     // free edge (or block centre) to decorate

    std::mt19937& rng() {
        static std::mt19937 r{std::random_device{}()};
        return r;
    }

    bool isBlock(GameObject* o) {
        return o->m_objectType == GameObjectType::Solid;
    }

    std::pair<int, int> cellOf(CCPoint p) {
        return {(int)std::floor(p.x / CELL), (int)std::floor(p.y / CELL)};
    }

    // Built-in style, used until you teach your own
    Style defaultStyle() {
        Style s;
        for (int id : {15, 16, 17}) s.sides[Top].push_back({{id, 0, 30, 0, false, false, 0, 0, 0}});
        for (int id : {18, 19, 20}) s.sides[Top].push_back({{id, 0, 30, 0, false, false, 0, 0, 0}});
        s.sides[Bottom].push_back({{41, 0, -30, 0, false, false, 0, 0, 0}});
        for (int id : {85, 86, 87}) s.sides[Fill].push_back({{id, 0, 0, 0, false, false, 0, 0, 0}});
        return s;
    }

    matjson::Value toJson(Style const& s) {
        auto root = matjson::Value::array();
        for (auto const& side : s.sides) {
            auto mods = matjson::Value::array();
            for (auto const& m : side) {
                auto arr = matjson::Value::array();
                for (auto const& p : m) {
                    auto v = matjson::Value::array();
                    for (double n : {(double)p.id, (double)p.dx, (double)p.dy, (double)p.rot,
                                     (double)p.fx, (double)p.fy, (double)p.color,
                                     (double)p.z, (double)p.order}) v.push(n);
                    arr.push(v);
                }
                mods.push(arr);
            }
            root.push(mods);
        }
        return root;
    }

    Style loadStyle() {
        auto saved = Mod::get()->getSavedValue<matjson::Value>("style");
        if (!saved.isArray() || saved.size() != SideCount) return defaultStyle();
        Style s;
        for (int i = 0; i < SideCount; i++) {
            for (auto const& mod : saved[i]) {
                Module m;
                for (auto const& v : mod) {
                    auto n = [&](int k) { return v[k].asDouble().unwrapOr(0); };
                    m.push_back({(int)n(0), (float)n(1), (float)n(2), (float)n(3),
                                 n(4) != 0, n(5) != 0, (int)n(6), (int)n(7), (int)n(8)});
                }
                if (!m.empty()) s.sides[i].push_back(m);
            }
        }
        return s;
    }

    std::vector<Slot> findSlots(CCArray* selected) {
        std::set<std::pair<int, int>> used;
        std::vector<GameObject*> blocks;
        for (auto o : CCArrayExt<GameObject*>(selected)) {
            if (!isBlock(o)) continue;
            blocks.push_back(o);
            used.insert(cellOf(o->getPosition()));
        }
        std::sort(blocks.begin(), blocks.end(), [](GameObject* a, GameObject* b) {
            auto p = a->getPosition(), q = b->getPosition();
            return p.x != q.x ? p.x < q.x : p.y < q.y;
        });
        int const dirs[4][2] = {{0, 1}, {0, -1}, {-1, 0}, {1, 0}};
        std::vector<Slot> slots;
        for (auto o : blocks) {
            auto p = o->getPosition();
            auto c = cellOf(p);
            bool inner = true;
            for (int i = 0; i < 4; i++) {
                if (!used.count({c.first + dirs[i][0], c.second + dirs[i][1]})) {
                    slots.push_back({p, i});
                    inner = false;
                }
            }
            if (inner) slots.push_back({p, Fill});
        }
        return slots;
    }

    // Random choice without the same module twice in a row, with gaps for variety
    std::vector<int> proceduralPicks(Style const& s, std::vector<Slot> const& slots) {
        int last[SideCount] = {-1, -1, -1, -1, -1};
        auto density = Mod::get()->getSettingValue<int64_t>("density");
        std::vector<int> out;
        for (auto const& slot : slots) {
            int n = (int)s.sides[slot.side].size();
            if (n == 0 || (int)(rng()() % 100) >= density) { out.push_back(-1); continue; }
            int i = (int)(rng()() % n);
            if (n > 1 && i == last[slot.side]) i = (i + 1) % n;
            last[slot.side] = i;
            out.push_back(i);
        }
        return out;
    }

    std::string buildPrompt(Style const& s, std::vector<Slot> const& slots) {
        std::string p =
            "You decorate a Geometry Dash structure. For every slot pick a module index "
            "for that slot's side, or -1 to leave it empty. Make it rhythmic and varied: "
            "repeat motifs, mirror them, keep some breathing space, no random noise. Theme: ";
        p += Mod::get()->getSettingValue<std::string>("theme");
        p += "\nModules (index: object ids):\n";
        for (int side = 0; side < SideCount; side++) {
            p += NAMES[side];
            p += ":";
            for (size_t i = 0; i < s.sides[side].size(); i++) {
                p += fmt::format(" {}=[", i);
                for (auto const& pc : s.sides[side][i]) p += fmt::format("{},", pc.id);
                p += "]";
            }
            p += "\n";
        }
        p += "Slots (x,y in blocks, side):\n";
        for (auto const& sl : slots) {
            p += fmt::format("{},{},{};", cellOf(sl.pos).first, cellOf(sl.pos).second, NAMES[sl.side]);
        }
        p += fmt::format("\nReturn only a JSON array of exactly {} integers.", slots.size());
        return p;
    }
}

class $modify(DecoUI, EditorUI) {
    struct Fields {
        async::TaskHolder<web::WebResponse> request;
        bool busy = false;
    };

    bool init(LevelEditorLayer* layer) {
        if (!EditorUI::init(layer)) return false;

        auto menu = CCMenu::create();
        menu->setID("deco-menu"_spr);
        auto add = [&](char const* text, SEL_MenuHandler cb, float y) {
            auto spr = ButtonSprite::create(text);
            spr->setScale(.55f);
            auto btn = CCMenuItemSpriteExtra::create(spr, this, cb);
            btn->setPosition({0.f, y});
            menu->addChild(btn);
        };
        add("Deco", menu_selector(DecoUI::onDeco), 30.f);
        add("Learn", menu_selector(DecoUI::onLearn), 0.f);
        add("Reset", menu_selector(DecoUI::onReset), -30.f);
        auto win = CCDirector::get()->getWinSize();
        menu->setPosition({win.width - 40.f, win.height / 2 + 30.f});
        this->addChild(menu, 100);
        return true;
    }

    void say(std::string const& text, NotificationIcon icon = NotificationIcon::Info) {
        Notification::create(text, icon)->show();
    }

    // Select blocks together with hand-made deco, then press Learn
    void onLearn(CCObject*) {
        auto sel = this->getSelectedObjects();
        std::vector<GameObject*> blocks, decos;
        for (auto o : CCArrayExt<GameObject*>(sel)) {
            if (isBlock(o)) blocks.push_back(o);
            else if (o->m_objectType == GameObjectType::Decoration) decos.push_back(o);
        }
        if (blocks.empty() || decos.empty()) return say("Select blocks AND deco", NotificationIcon::Error);

        std::map<std::pair<GameObject*, int>, Module> groups;
        for (auto d : decos) {
            GameObject* best = nullptr;
            float dist = 61.f;
            for (auto b : blocks) {
                float v = ccpDistance(d->getPosition(), b->getPosition());
                if (v < dist) { dist = v; best = b; }
            }
            if (!best) continue;
            auto off = d->getPosition() - best->getPosition();
            int side = Fill;
            if (std::abs(off.x) > 5 || std::abs(off.y) > 5) {
                if (std::abs(off.y) >= std::abs(off.x)) side = off.y > 0 ? Top : Bottom;
                else side = off.x > 0 ? Right : Left;
            }
            groups[{best, side}].push_back({
                d->m_objectID, off.x, off.y, d->getRotation(), d->isFlipX(), d->isFlipY(),
                d->m_baseColor ? (int)d->m_baseColor->m_colorID : 0,
                (int)d->m_zLayer, (int)d->m_zOrder
            });
        }

        Style s;
        for (auto const& [key, m] : groups) s.sides[key.second].push_back(m);
        Mod::get()->setSavedValue("style", toJson(s));
        say(fmt::format("Style learned: {} modules", groups.size()), NotificationIcon::Success);
    }

    void onReset(CCObject*) {
        Mod::get()->setSavedValue("style", matjson::Value());
        say("Default style restored");
    }

    void place(Style const& s, std::vector<Slot> const& slots, std::vector<int> const& picks) {
        auto made = CCArray::create();
        for (size_t i = 0; i < slots.size() && i < picks.size(); i++) {
            auto const& mods = s.sides[slots[i].side];
            if (picks[i] < 0 || picks[i] >= (int)mods.size()) continue;
            for (auto const& p : mods[picks[i]]) {
                auto obj = m_editorLayer->createObject(p.id, slots[i].pos + ccp(p.dx, p.dy), false);
                if (!obj) continue;
                obj->setRotation(p.rot);
                obj->setFlipX(p.fx);
                obj->setFlipY(p.fy);
                obj->m_isNoTouch = true;   // never affects gameplay
                if (p.color > 0 && obj->m_baseColor) obj->m_baseColor->m_colorID = p.color;
                if (p.z != 0) obj->m_zLayer = static_cast<ZLayer>(p.z);
                if (p.order != 0) obj->m_zOrder = p.order;
                made->addObject(obj);
            }
        }
        // New deco stays selected, so the trash button removes it at once
        this->deselectAll();
        if (made->count()) this->selectObjects(made, true);
        say(fmt::format("Placed {} objects", made->count()), NotificationIcon::Success);
    }

    void onDeco(CCObject*) {
        if (m_fields->busy) return say("AI is still thinking...");
        auto slots = findSlots(this->getSelectedObjects());
        if (slots.empty()) return say("Select solid blocks first", NotificationIcon::Error);
        if (slots.size() > MAX_SLOTS) return say("Too big, select a smaller part", NotificationIcon::Error);
        auto style = loadStyle();

        auto key = Mod::get()->getSettingValue<std::string>("api-key");
        if (!Mod::get()->getSettingValue<bool>("use-ai") || key.empty()) {
            return place(style, slots, proceduralPicks(style, slots));
        }

        auto part = matjson::makeObject({{"text", buildPrompt(style, slots)}});
        auto parts = matjson::Value::array();
        parts.push(part);
        auto contents = matjson::Value::array();
        contents.push(matjson::makeObject({{"parts", parts}}));
        auto body = matjson::makeObject({
            {"contents", contents},
            {"generationConfig", matjson::makeObject({{"responseMimeType", "application/json"}})}
        });

        auto url = fmt::format(
            "https://generativelanguage.googleapis.com/v1beta/models/{}:generateContent",
            Mod::get()->getSettingValue<std::string>("model"));

        web::WebRequest req;
        req.header("x-goog-api-key", key);
        req.bodyJSON(body);
        req.timeout(asp::Duration::fromSecs(90));

        m_fields->busy = true;
        say("Asking Gemini... don't move the structure");
        m_fields->request.spawn(req.post(url), [this, style, slots](web::WebResponse res) {
            m_fields->busy = false;
            std::vector<int> picks;
            if (res.ok()) {
                auto json = res.json().unwrapOrDefault();
                auto text = json["candidates"][0]["content"]["parts"][0]["text"].asString().unwrapOrDefault();
                auto parsed = matjson::parse(text);
                if (parsed.isOk()) {
                    auto arr = parsed.unwrap();
                    if (arr.isArray()) {
                        for (auto const& v : arr) picks.push_back((int)v.asInt().unwrapOr(-1));
                    }
                }
            }
            if (picks.empty()) {
                say(fmt::format("AI failed (code {}), used random", res.code()), NotificationIcon::Warning);
                picks = proceduralPicks(style, slots);
            }
            this->place(style, slots, picks);
        });
    }
};
