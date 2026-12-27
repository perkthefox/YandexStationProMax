#pragma once
#include "assistant/assistant_voices.hpp"
#include <algorithm>
#include <array>
#include <cstdio>
#include <cstring>
#include <string>
#include <utility>
#include <vector>

namespace openstation::tvapp {
inline std::string normalize(const std::string& raw) {
    std::string out;
    bool space = false;
    for (unsigned char c : voices_detail::lower_ascii_ru(raw)) {
        if (c <= 32) { space = true; continue; }
        if (space && !out.empty()) out += ' ';
        out += char(c);
        space = false;
    }
    return out;
}

inline std::string alias(std::string name) {
    for (const char* sep : {" ", ".", "-"}) {
        size_t i;
        while ((i = name.find(sep)) != std::string::npos) name.erase(i, 1);
    }
    if (name == "байлампа" || name == "байлампу" || name == "байлампе" || name == "билампа" ||
        name == "билампе" || name == "билампу" || name == "bylumpa" || name == "byлампа") return "bylampa";
    if (name == "лампа" || name == "лампе" || name == "лампу") return "lampa";
    if (name == "смарттуб" || name == "смарттюб" || name == "смарттубе" ||
        name == "смарттюбе" || name == "smarttubenext" || name == "смарттюбнекст") return "smarttube";
    if (name == "вквидео" || name == "вконтактевидео" || name == "вквидеотв" ||
        name == "vkвидео" || name == "вкvideo") return "vkvideo";
    if (name == "коди") return "kodi";
    if (name == "влс" || name == "виэлси" || name == "vlcforandroid") return "vlc";
    if (name == "плекс" || name == "плексе") return "plex";
    if (name == "джеллифин" || name == "джеллифине") return "jellyfin";
    if (name == "опенстейшн" || name == "старыйлаунчер") return "openstation";
    if (name == "кинопоиск" || name == "кинопоискhd" ||
        name == "яндекскинопоиск" || name == "кинопоиске" || name == "kinopoiskhd") return "kinopoisk";
    if (name == "ютуб" || name == "ютюб" || name == "ютубе" || name == "ютюбе") return "youtube";
    if (name == "рутуб" || name == "рутюб" || name == "рутубе" || name == "рутюбе") return "rutube";
    if (name == "окко") return "okko";
    if (name == "иви") return "ivi";
    if (name == "винк" || name == "винке") return "wink";
    if (name == "старт" || name == "старте") return "start";
    if (name == "премьер" || name == "премьере") return "premier";
    return name;
}

inline std::string display_name(const std::string& pkg, const std::string& label = {}) {
    if (pkg == "com.perkthefox.station.home") return "Главный экран";
    if (pkg == "com.openstation.launcher") return "OpenStation";
    if (pkg == "top.rootu.bylumpa") return "BYLAMPA";
    if (!label.empty() && label != pkg) return label;
    if (pkg == "org.smarttube.stable" || pkg == "com.liskovsoft.smarttubetv.beta" || pkg == "com.liskovsoft.smarttubetv") return "SmartTube";
    if (pkg == "com.google.android.youtube.tv") return "YouTube";
    if (pkg == "org.videolan.vlc") return "VLC";
    if (pkg == "org.xbmc.kodi") return "Kodi";
    if (pkg == "com.yandex.devices.appstore") return "Магазин приложений Яндекса";
    return pkg;
}

inline bool current_target(const std::string& name) {
    const auto q = normalize(name);
    return name.empty() || q == "current" || q == "текущее" || q == "текущее приложение" ||
           q == "здесь" || q == "на экране" || q == "текущий экран" || q == "открытое приложение";
}

inline bool sensitive_window(const std::string& window) {
    const auto w = normalize(window);
    if (w.empty() || w.find('/') == std::string::npos) return true;
    for (const char* marker : {"permissioncontroller", "packageinstaller", "com.android.systemui/",
        "com.android.settings/", "setupwizard", "com.openstation.ime/", "password", "passcode",
        "accountpicker", "passport", "credential", "oauth", "authactivity", "signin", "login",
        "payment", "paywall", "checkout", "billing", "pinentry", "lockscreen", "keyguard"})
        if (w.find(marker) != std::string::npos) return true;
    return false;
}

// Strip only well-defined wrappers. A movie title, negation, room or second
// command must never collapse to a match for the first installed app.
inline std::string app_query(std::string q) {
    for (const auto* prefix : {"пожалуйста, ", "пожалуйста ", "открой ", "запусти ", "перейди в ",
                               "в приложении ", "в приложение ", "приложение ", "в кинотеатре ", "в "}) {
        if (q.rfind(prefix,0) == 0) q.erase(0,std::strlen(prefix));
    }
    for (const auto* suffix : {", пожалуйста", " пожалуйста", " на телевизоре", " на тв", " на станции"}) {
        const auto n = std::strlen(suffix);
        if (q.size() > n && q.compare(q.size()-n,n,suffix) == 0) q.resize(q.size()-n);
    }
    if (q.size() > 4 && q.rfind("«",0) == 0 && q.compare(q.size()-2,2,"»") == 0)
        q = q.substr(2,q.size()-4);
    return q;
}

inline int rank(const std::string& request, const std::string& pkg, const std::string& label) {
    const auto q = app_query(normalize(request));
    if (q.empty()) return 0;
    if (q == normalize(pkg)) return 4;
    const auto display = normalize(display_name(pkg,label));
    if (q == display || q == normalize(label)) return 3;
    const auto id = alias(q);
    if (id.empty()) return 0;
    if (id == alias(display)) return 2;
    if ((id == "lampa" && pkg == "top.rootu.bylumpa") ||
        (id == "youtube" && alias(display) == "smarttube")) return 1;
    for (const std::string suffix : {" tv", " тв", " для android tv", " для тв"}) {
        if (display.size() > suffix.size() && display.compare(display.size()-suffix.size(),suffix.size(),suffix) == 0 &&
            alias(display.substr(0,display.size()-suffix.size())) == id) return 2;
    }
    if (id.size() < 3 || id == "android" || id == "com" || id == "org" || id == "яндекс" ||
        id == "yandex" || id == "видео" || id == "кино" || id == "video" || id == "google") return 0;
    std::string path = "." + normalize(pkg) + ".";
    if (path.find("." + id + ".") != std::string::npos) return 1;
    return normalize(label).rfind(q + " ", 0) == 0 ? 1 : 0;
}

inline bool music_app(const std::string& raw) {
    const auto q = alias(normalize(raw));
    return q == "музыка" || q == "music" || q == "яндексмузыка" || q == "yandexmusic" ||
           q == "яндексmusic" || q == "yandexмузыка" || q == "ruyandexmusic" ||
           q == "comopenstationmusic" || q == "__ym__" || q == "xlam" || q == "xlamusic" || q == "ям" ||
           q.rfind("яндексмузыка·", 0) == 0;
}

inline bool is_step(const std::string& s) {
    return s == "open" || s == "search" || s == "play" || s == "inspect" || s == "key" || s == "type" || s == "select" || s == "focus";
}
inline bool valid_key(const std::string& k) {
    return k == "up" || k == "down" || k == "left" || k == "right" ||
           k == "back" || k == "center" || k == "search";
}
inline bool valid_text(const std::string& s) {
    return !s.empty() && s.size() <= 300 && !normalize(s).empty() &&
        std::none_of(s.begin(), s.end(), [](unsigned char ch){ return ch < 32 || ch == 127; });
}
inline bool started(int code, const std::string& output) {
    return code == 0 && output.find("Error") == std::string::npos &&
        output.find("Exception") == std::string::npos && output.find("Permission Denial") == std::string::npos &&
        output.find("unable to resolve") == std::string::npos;
}
// A card may say "Дюна, 2021, фильм" while the media session uses
// "Дюна (2021)". An unpunctuated year in a label can be part of a title.
struct MovieTitle {
    std::string name, year, metadata;
};
inline MovieTitle movie_title(const std::string& label, bool request = false) {
    for (size_t pos = 2; pos+4 <= label.size(); ++pos) {
        if (label[pos-1] != ' ' && label[pos-1] != '(') continue;
        if ((label.compare(pos,2,"19") && label.compare(pos,2,"20")) ||
            label.find_first_not_of("0123456789",pos) < pos+4) continue;
        auto end = pos+4;
        const bool paren = label.compare(pos-2,2," (") == 0;
        const bool comma = label.compare(pos-2,2,", ") == 0;
        // A spoken "2021 года" is explicit. Never discard arbitrary digits
        // from the title, e.g. "Дюна 2" or "Бегущий по лезвию 2049".
        bool explicit_year = false;
        for (const char* suffix : {" года"," год"," г."}) {
            if (label.compare(end,std::strlen(suffix),suffix) != 0) continue;
            end += std::strlen(suffix);
            explicit_year = true;
            break;
        }
        if (!paren && !comma && ((!request && !explicit_year) || label[pos-1] != ' ' || end != label.size())) continue;
        if (paren && (end == label.size() || label[end++] != ')')) continue;
        if (end != label.size() && label.compare(end,2,", ") != 0) continue;
        const auto name = label.substr(0,pos-(paren || comma ? 2 : 1));
        if (!name.empty()) return {name,label.substr(pos,4),end == label.size() ? "" : label.substr(end+2)};
    }
    return {label,{},{}};
}
// Parse only a complete, explicitly numbered suffix. "Серия 3" and
// "3 серия" can agree, but a bare 3 is part of a name, never an episode.
struct Episode {
    std::string name;
    int season = 0, number = 0;
};
inline Episode episode(std::string text) {
    auto number = [](const std::string& token) {
        if (token.empty() || token.size() > 4) return 0;
        int n = 0;
        for (char c : token) {
            if (c < '0' || c > '9') return 0;
            n = n * 10 + c - '0';
        }
        return n;
    };
    auto take_word = [](std::string& s) {
        const auto space = s.rfind(' ');
        const auto word = s.substr(space == std::string::npos ? 0 : space+1);
        s.resize(space == std::string::npos ? 0 : space);
        if (!s.empty() && s.back() == ',') s.pop_back();
        return word;
    };
    auto prefix = text;
    auto last = take_word(prefix);
    if (!last.empty() && last.front() == 's') {
        const auto e = last.find('e',1);
        if (e != std::string::npos) {
            const int season = number(last.substr(1,e-1)), part = number(last.substr(e+1));
            if (season && part) return {prefix,season,part};
        }
    }
    auto take_index = [&](bool season) {
        auto rest = text;
        auto a = take_word(rest), b = take_word(rest);
        if (number(b)) std::swap(a,b);
        const bool marker = season ? (b == "сезон" || b == "season")
            : (b == "серия" || b == "серию" || b == "эпизод" || b == "episode");
        const int n = marker ? number(a) : 0;
        if (n) text = std::move(rest);
        return n;
    };
    const int part = take_index(false);
    const int season = take_index(true);
    return {text,season,part};
}
inline bool title_matches(const std::string& raw, const std::string& query) {
    const auto label = normalize(raw), q = normalize(query);
    if (q.empty() || label.empty()) return false;
    if (label == q) return true;
    const auto a = episode(label), b = episode(q);
    if (a.season != b.season || a.number != b.number) return false;
    if (a.name == b.name) return true;
    const auto actual = movie_title(a.name);
    if (actual.year.empty()) return false;
    // Unidentified metadata can name another part, bonus or trailer.
    auto movie = [](const std::string& m) { return m.empty() || m == "фильм" || m == "movie"; };
    if (!movie(actual.metadata) && actual.metadata != "null") return false;
    if (actual.name == b.name) return true;
    const auto requested = movie_title(b.name,true);
    return movie(requested.metadata) && actual.name == requested.name && actual.year == requested.year;
}
inline bool playing(const std::string& media, const std::string& pkg, const std::string& title) {
    const auto prefix = pkg + " [3]: ";
    if (!valid_text(title) || media.rfind(prefix,0) != 0) return false;
    auto name = normalize(media.substr(prefix.size()));
    // Only remove trailing absent MediaDescription fields. Never strip
    // real qualifiers such as ", null, Трейлер" or ", часть 2".
    const std::string suffix = ", null, null";
    if (name.size() > suffix.size() && name.compare(name.size()-suffix.size(),suffix.size(),suffix) == 0)
        name.resize(name.size()-suffix.size());
    else if (name.size() > 6 && name.compare(name.size()-6,6,", null") == 0)
        name.resize(name.size()-6);
    return name != "null" && title_matches(name,title);
}
inline bool restricted(const std::string& text) {
    const auto n = normalize(text);
    for (const char* s : {"купи", "оплат", "платёж", "подпис", "подтверд", "аренд", "₽", "руб.",
        "бесплатно на", "пробный период", "оформить", "разрешить", "удалить", "сбросить",
        "пароль", "войти", "авторизац", "пин-код", "код из", "sign in", "subscribe", "purchase",
        "delete", "allow", "rent ", "buy", "pay ", "pin code", "password", "confirm", "free trial",
        "покуп", "платеж", "списан", "продлить", "привязать", "зарегистр", "отправить код",
        "пополнить", "отключить защиту", "подключить", "предоставить доступ", "активировать",
        "log in", "checkout", "payment", "authorize", "upgrade", "register", "renew", "$", "€"})
        if (n.find(s) != std::string::npos) return true;
    return n == "да" || n == "yes" || n == "ok" || n == "ок" || n == "продолжить" || n == "далее" ||
           n == "pay" || n == "rent" || n == "next" || n == "согласен" || n == "согласиться" ||
           n == "continue" || n == "accept" || n == "принять" || n == "pin";
}

// Android UiAutomator produces double-quoted XML attributes. Decode entities
// once, after finding the end of the attribute, never as part of markup.
inline std::string attr(const std::string& tag, const std::string& field) {
    const auto key = " " + field + "=\"";
    auto p = tag.find(key);
    if (p == std::string::npos) return {};
    p += key.size();
    const auto end = tag.find('"',p);
    if (end == std::string::npos) return {};
    auto v = tag.substr(p,end-p);
    for (auto ent : {std::pair{"&quot;", '"'}, {"&apos;", '\''}, {"&lt;", '<'}, {"&gt;", '>'}, {"&amp;", '&'}}) {
        size_t i = 0;
        while ((i = v.find(ent.first, i)) != std::string::npos) {
            v.replace(i, std::strlen(ent.first), 1, ent.second);
            ++i;
        }
    }
    return v;
}

struct Item {
    std::string text, description;
    int x = -1, y = -1;
    bool focused = false, editor = false, enabled = false, search_field = false, protected_action = false;
    std::string role;
    std::array<int,4> bounds{};
    bool interactive = false;
    std::string video_token; // ephemeral Android view reference, never sent to the model
    // Expose the qualifiers used to choose between otherwise identical
    // titles. A generic text must not hide a trailer or a different year.
    const std::string* qualified_label() const {
        if (text.empty()) return &description;
        if (description.empty()) return &text;
        const auto label = normalize(text), desc = normalize(description);
        auto extends = [](const std::string& a, const std::string& b) {
            return a.rfind(b + ", ",0) == 0 || a.rfind(b + " (",0) == 0 ||
                   (a != b && episode(a).name == b);
        };
        if (extends(desc,label)) return &description;
        if (extends(label,desc)) return &text;
        const auto detail = movie_title(desc);
        if (!detail.year.empty() && detail.name == movie_title(label).name) return &description;
        return nullptr;
    }
    const std::string& display_label() const {
        const auto* detail = qualified_label();
        return detail ? *detail : text;
    }
    bool matches(const std::string& q) const {
        if (const auto* detail = qualified_label()) return title_matches(*detail,q);
        return title_matches(text,q) || title_matches(description,q);
    }
    bool playback_target(const std::string& title) const {
        const auto label = normalize(display_label());
        return matches(title) || label == "смотреть" || label == "воспроизвести" ||
               label == "продолжить просмотр" || label == "play" || label == "watch";
    }
    bool blocked() const { return protected_action || restricted(text) || restricted(description); }
    bool accepts_query() const {
        return focused && editor && search_field && enabled && !blocked();
    }
    bool empty_query() const {
        const auto label = normalize(text);
        return label.empty() || label == "поиск" || label == "search";
    }
};
struct Screen {
    std::vector<Item> items;
    bool secret = false;
    bool readable = false;
    int64_t visible_widget_id = 0;
    bool video_row = false;
    std::string section;
    int64_t revision = 0;
    bool image_allowed = true;
    const Item* focused() const {
        const Item* found = nullptr;
        for (const auto& i : items) if (i.focused) {
            if (found) return nullptr;
            found = &i;
        }
        return found;
    }
    bool has_query(const std::string& q) const {
        if (!valid_text(q)) return false;
        for (const auto& i : items)
            if (i.enabled && i.editor && i.search_field && !i.blocked() && !i.empty_query() && normalize(i.text) == normalize(q))
                return true;
        return false;
    }
    bool protected_label(const std::string& raw) const {
        const auto q = normalize(raw);
        if (secret || restricted(q)) return true;
        for (const auto& i : items) if (i.matches(q) && i.blocked()) return true;
        return false;
    }
    const Item* unique(const std::string& raw) const {
        const auto q = normalize(raw);
        if (secret || q.empty() || restricted(q)) return nullptr;
        const Item* found = nullptr;
        for (const auto& i : items) {
            if (!i.matches(q) || !i.enabled || (i.editor && !(i.search_field && (q == "поиск" || q == "search"))))
                continue;
            if (i.blocked() || (i.x<0 && !video_row) || (found && (video_row || found->x!=i.x || found->y!=i.y))) return nullptr;
            found = &i;
        }
        return found;
    }
};
inline Screen read_screen(const std::string& xml, const std::string& pkg) {
    Screen screen;
    if (xml.find("</hierarchy>") == std::string::npos) return screen;
    struct Parent {
        size_t first;
        bool disabled, protected_action, interactive;
    };
    std::vector<Parent> stack;
    size_t pos = 0;
    while ((pos = xml.find('<', pos)) != std::string::npos) {
        if (xml.compare(pos,7,"</node>") == 0) {
            if (stack.empty()) return {};
            const auto parent = stack.back();
            stack.pop_back();
            // TV cards often split the action, price and focus across siblings.
            if (parent.interactive && parent.protected_action) {
                for (auto k=parent.first; k<screen.items.size(); ++k)
                    screen.items[k].protected_action = true;
            } else if (parent.interactive && parent.first < screen.items.size()) {
                // Leanback places focus on a card container, with the title
                // on a non-focusable child. Expose a single unambiguous label.
                auto& card = screen.items[parent.first];
                if (card.focused && !card.editor && card.text.empty() && card.description.empty() &&
                    parent.first+2 == screen.items.size()) {
                    auto& child = screen.items.back();
                    if (card.enabled && child.enabled && !child.editor && !child.blocked() && !child.focused) {
                        card.text = std::move(child.text);
                        card.description = std::move(child.description);
                        card.x = child.x;
                        card.y = child.y;
                        card.bounds = child.bounds;
                        screen.items.pop_back();
                    }
                }
            }
            pos += 7;
            continue;
        }
        if (xml.compare(pos,6,"<node ") != 0) { ++pos; continue; }
        size_t end = pos + 6;
        bool in_quote = false;
        while (end < xml.size()) {
            const char ch = xml[end];
            if (ch == '"') in_quote = !in_quote;
            else if (ch == '>' && !in_quote) break;
            ++end;
        }
        if (end >= xml.size()) return {};
        auto tag = xml.substr(pos, end-pos);
        pos = end+1;
        if (stack.size() > 96) return {};
        const auto package = attr(tag,"package");
        if (!package.empty() && package != pkg) return {};
        const bool disabled = (!stack.empty() && stack.back().disabled) ||
                              attr(tag,"enabled") == "false" || attr(tag,"visible-to-user") == "false";
        const auto cls = attr(tag,"class");
        auto id = normalize(attr(tag,"resource-id"));
        const auto slash = id.rfind('/');
        if (slash != std::string::npos) id.erase(0,slash+1);
        Item i;
        i.text = attr(tag,"text");
        i.description = attr(tag,"content-desc");
        i.focused = attr(tag,"focused") == "true";
        i.editor = cls.find("EditText") != std::string::npos || cls.find("AutoComplete") != std::string::npos ||
                   attr(tag,"editable") == "true";
        i.enabled = !disabled && attr(tag,"enabled") == "true";
        i.interactive = i.focused || attr(tag,"clickable")=="true" || attr(tag,"focusable")=="true" ||
            std::any_of(stack.begin(),stack.end(),[](const Parent& parent){return parent.interactive;});
        i.role = i.editor ? "field" : i.interactive ? "button" : "text";
        if (i.editor && !i.text.empty()) screen.image_allowed=false;
        if (!i.editor && i.text.empty() && i.description.empty() &&
            (attr(tag,"clickable") == "true" || i.focused) &&
            (id == "search" || id == "search_button" || id == "btn_search" || id == "action_search" ||
             id == "search_icon" || id == "menu_search"))
            i.description = "Поиск";
        const auto desc = normalize(i.description);
        const auto label = normalize(i.text);
        const bool sensitive_field = i.editor && (id.find("pass") != std::string::npos ||
            id.find("otp") != std::string::npos || id.find("login") != std::string::npos ||
            id.find("card") != std::string::npos || id.find("phone") != std::string::npos ||
            id.find("pin") != std::string::npos || id.find("email") != std::string::npos);
        const auto private_prompt = [](const std::string& n) {
            for (const auto* marker : {"введите код", "введите пароль", "код подтверждения", "код для входа",
                "код из смс", "подтвердите оплату", "отсканируйте qr", "enter pin", "enter password",
                "verification code", "one-time code", "scan the qr", "sign in with code"})
                if (n.find(marker) != std::string::npos) return true;
            return false;
        };
        if (attr(tag,"password") == "true" || sensitive_field || private_prompt(label) ||
            private_prompt(desc) || id == "qr_code" || id == "qrcode" || id == "login_code") {
            screen.secret = true;
            screen.items.clear();
            return screen;
        }
        i.protected_action = (!stack.empty() && stack.back().protected_action) || restricted(id) ||
            id.find("subscribe") != std::string::npos || id.find("purchase") != std::string::npos ||
            id.find("login") != std::string::npos || id.find("payment") != std::string::npos ||
            id.find("btn_pay") != std::string::npos || id.find("paywall") != std::string::npos;
        const bool unsafe = i.blocked();
        if (unsafe) {
            for (auto p=stack.rbegin(); p!=stack.rend(); ++p) if (p->interactive) {
                p->protected_action = true;
                break;
            }
        }
        if (tag.back() != '/') {
            const bool interactive = attr(tag,"clickable") == "true" || i.focused;
            stack.push_back({screen.items.size(),disabled,unsafe,interactive});
        }
        if (package != pkg) continue;
        screen.readable = true;
        if (i.editor) {
            const auto hint = normalize(attr(tag,"hint"));
            i.search_field = id.find("search") != std::string::npos || id == "query" ||
                cls.find("Search") != std::string::npos || desc.find("поиск") != std::string::npos ||
                desc.find("search") != std::string::npos || hint.find("поиск") != std::string::npos ||
                hint.find("search") != std::string::npos || label == "поиск" || label == "search";
        }
        if (!i.focused && !i.editor && i.text.empty() && i.description.empty()) continue;
        int l,t,r,b;
        if (std::sscanf(attr(tag,"bounds").c_str(),"[%5d,%5d][%5d,%5d]",&l,&t,&r,&b) == 4 &&
            l >= 0 && t >= 0 && r > l && b > t && r <= 8192 && b <= 8192) {
            i.x = (l+r)/2;
            i.y = (t+b)/2;
            i.bounds = {l,t,r,b};
        }
        screen.items.push_back(std::move(i));
    }
    if (!stack.empty()) return {};
    return screen;
}
} // namespace openstation::tvapp
