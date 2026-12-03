/* The Agenda as the Palm's Date Book; see palm_datebook.h.
 *
 * Record layout (Palm OS DateDB.h, big endian): start hour, start minute,
 * end hour, end minute (all 0xFF for no time), packed date (year-1904 << 9
 * | month << 5 | day), flags (alarm 0x4000, repeat 0x2000, note 0x1000,
 * exceptions 0x0800, description 0x0400), then in that order the alarm
 * (advance s8, unit u8: 0 minutes, 1 hours, 2 days), the repeat (type,
 * pad, end date or 0xFFFF, frequency, repeatOn, start of week, pad), the
 * exceptions (count, dates), description and note as C strings in
 * Windows-1252, the Palm's Latin set. */
#if (HAVE_MACHINE_AGENDA && HAVE_MACHINE_PALM) || defined(PALM_DATEBOOK_HOST)

#include "palm_datebook.h"

#include <algorithm>
#include <cstring>
#include <set>
#include <vector>

#include "model/appt.h"
#include "store/birthdays.h"
#include "store/storage.h"

namespace {

enum { R_NONE = 0, R_DAILY = 1, R_WEEKLY = 2, R_MONTHLY_BY_DATE = 4, R_YEARLY = 5 };

int palm_kind(Rule::Kind k)
{
    switch (k) {
        case Rule::Daily: return R_DAILY;
        case Rule::Weekly: return R_WEEKLY;
        case Rule::Monthly: return R_MONTHLY_BY_DATE;
        case Rule::Yearly: return R_YEARLY;
        default: return R_NONE;
    }
}

bool in_range(const Date &d) { return d.y >= 1904 && d.y <= 2031; }
uint16_t packed(const Date &d) { return (uint16_t)((d.y - 1904) << 9 | d.m << 5 | d.d); }
Date from_key(int k) { Date d; d.y = k / 10000; d.m = k / 100 % 100; d.d = k % 100; return d; }

void be16(std::string &o, unsigned v) { o += (char)(v >> 8); o += (char)v; }
void be32(std::string &o, uint32_t v) { be16(o, v >> 16); be16(o, v & 0xFFFF); }

/* UTF-8 to Windows-1252, '?' for what it lacks (Python's 'replace'). */
std::string cp1252(const std::string &s)
{
    static const uint16_t hi[32] = {0x20AC, 0, 0x201A, 0x0192, 0x201E, 0x2026, 0x2020, 0x2021,
                                    0x02C6, 0x2030, 0x0160, 0x2039, 0x0152, 0, 0x017D, 0,
                                    0, 0x2018, 0x2019, 0x201C, 0x201D, 0x2022, 0x2013, 0x2014,
                                    0x02DC, 0x2122, 0x0161, 0x203A, 0x0153, 0, 0x017E, 0x0178};
    std::string o;
    for (size_t i = 0; i < s.size();) {
        const unsigned char c = (unsigned char)s[i];
        unsigned cp, n;
        if (c < 0x80) { cp = c; n = 1; }
        else if ((c & 0xE0) == 0xC0) { cp = c & 0x1F; n = 2; }
        else if ((c & 0xF0) == 0xE0) { cp = c & 0x0F; n = 3; }
        else if ((c & 0xF8) == 0xF0) { cp = c & 0x07; n = 4; }
        else { o += '?'; i++; continue; }
        if (i + n > s.size()) { o += '?'; break; }
        for (unsigned k = 1; k < n; k++) cp = cp << 6 | ((unsigned char)s[i + k] & 0x3F);
        i += n;
        if (cp < 0x80 || (cp >= 0xA0 && cp <= 0xFF)) { o += (char)cp; continue; }
        char out = '?';
        for (int k = 0; k < 32; k++)
            if (hi[k] && hi[k] == cp) { out = (char)(0x80 + k); break; }
        o += out;
    }
    return o;
}

void palm_text(std::string &o, const std::string &s, size_t limit)
{
    std::string b = cp1252(s);
    if (b.size() > limit) b.resize(limit);
    std::replace(b.begin(), b.end(), '\0', ' ');
    o += b;
    o += '\0';
}

bool record(const Appt &a, std::string &out)
{
    const Rule &r = a.rule;
    if (!in_range(a.date) || (r.has_until && !in_range(r.until))) return false;
    for (int k : r.except)
        if (!in_range(from_key(k))) return false;
    std::string o;
    if (a.start >= 0) {
        int end = a.end >= a.start ? a.end : a.start;
        end = std::min(end, 23 * 60 + 59);
        o += (char)(a.start / 60); o += (char)(a.start % 60);
        o += (char)(end / 60); o += (char)(end % 60);
    } else {
        o.append(4, '\xff');
    }
    unsigned flags = 0x0400;  // always a description
    std::string tail;
    if (a.alarm >= 0) {
        flags |= 0x4000;
        const int adv = a.alarm;
        int n, unit;
        if (adv <= 99) { n = adv; unit = 0; }
        else if (adv % 1440 == 0 && adv / 1440 <= 99) { n = adv / 1440; unit = 2; }
        else if (adv / 60 <= 99) { n = adv / 60; unit = 1; }
        else { n = std::min(adv / 1440, 99); unit = 2; }
        tail += (char)n; tail += (char)unit;
    }
    const int kind = palm_kind(r.kind);
    if (kind != R_NONE) {
        flags |= 0x2000;
        unsigned on = 0;
        if (kind == R_WEEKLY)  // the Agenda's bit 0 is Monday, the Palm's Sunday
            for (int i = 0; i < 7; i++)
                if (r.days & (1 << i)) on |= 1 << ((i + 1) % 7);
        tail += (char)kind; tail += '\0';
        be16(tail, r.has_until ? packed(r.until) : 0xFFFF);
        tail += (char)1; tail += (char)on; tail += '\0'; tail += '\0';
    }
    if (!a.note.empty()) flags |= 0x1000;
    if (!r.except.empty()) {
        flags |= 0x0800;
        be16(tail, (unsigned)r.except.size());
        for (int k : r.except) be16(tail, packed(from_key(k)));
    }
    palm_text(tail, a.title.empty() ? "(sem t\xC3\xADtulo)" : a.title, 255);
    if (!a.note.empty()) palm_text(tail, a.note, 4095);
    be16(o, packed(a.date));
    be16(o, flags);
    out = o + tail;
    return true;
}

std::vector<std::string> sorted_list(Storage *card, const std::string &dir)
{
    std::vector<std::string> names;
    card->list(dir, &names);
    std::sort(names.begin(), names.end());
    return names;
}

bool all_digits(const std::string &s)
{
    return !s.empty() && std::all_of(s.begin(), s.end(), [](char c) { return c >= '0' && c <= '9'; });
}

bool ends_with(const std::string &s, const char *tail)
{
    const size_t n = strlen(tail);
    return s.size() >= n && s.compare(s.size() - n, n, tail) == 0;
}

Month read_month(Storage *card, const std::string &path)
{
    std::string text;
    return card->read(path, &text) ? parse_month(text) : Month{};
}

}  // namespace

std::string palm_datebook_build(Storage *card, uint32_t palm_now, DatebookCounts *counts)
{
    DatebookCounts c = {};
    std::vector<Appt> own;
    for (const std::string &y : sorted_list(card, "/agenda")) {
        if (!all_digits(y)) continue;
        for (const std::string &f : sorted_list(card, "/agenda/" + y)) {
            if (!ends_with(f, ".txt")) continue;
            Month m = read_month(card, "/agenda/" + y + "/" + f);
            own.insert(own.end(), m.appts.begin(), m.appts.end());
        }
    }
    const std::vector<Appt> series = read_month(card, "/agenda/repetidos.txt").appts;

    // The iCloud events the Agenda hides as its own: linked by UID, or the same appointment that day.
    std::set<std::string> linked;
    std::string text;
    if (card->read("/agenda/icloud-estado.txt", &text)) {
        size_t p = 0;
        while (p < text.size()) {
            size_t e = text.find('\n', p);
            if (e == std::string::npos) e = text.size();
            std::string line = text.substr(p, e - p);
            p = e + 1;
            if (!line.empty() && line.back() == '\r') line.pop_back();
            if (line.empty() || line[0] == '#') continue;
            linked.insert(line.substr(0, line.find('\t')));
        }
    }
    std::vector<Appt> cloud;
    for (Appt a : read_month(card, "/agenda/icloud.txt").appts) {
        a.rule = Rule{};
        bool hide = !a.uid.empty() && linked.count(a.uid);
        for (size_t i = 0; !hide && i < own.size(); i++)
            hide = own[i].date == a.date && same_appt(own[i], a);
        for (size_t i = 0; !hide && i < series.size(); i++)
            hide = occurs_on(series[i], a.date) && same_appt(series[i], a);
        if (hide) c.hidden++;
        else cloud.push_back(a);
    }

    std::vector<Appt> bdays;
    Birthdays birthdays(card);
    for (const Birthday &b : birthdays.all()) {
        Appt a;
        a.date.y = b.y >= 1904 && b.y <= 2031 ? b.y : 2000;
        if (b.m == 2 && b.d == 29 && a.date.y % 4) a.date.y = 2000;
        a.date.m = b.m;
        a.date.d = b.d;
        a.title = b.name + (b.y > 0 ? " (" + std::to_string(b.y) + ")" : "");
        a.rule.kind = Rule::Yearly;
        bdays.push_back(a);
    }
    c.own = own.size();
    c.series = series.size();
    c.cloud = cloud.size();
    c.birthdays = bdays.size();

    std::vector<Appt> appts = own;
    appts.insert(appts.end(), series.begin(), series.end());
    appts.insert(appts.end(), cloud.begin(), cloud.end());
    appts.insert(appts.end(), bdays.begin(), bdays.end());
    // DateDB keeps the repeating appointments first, then the rest by date and time, untimed first.
    std::stable_sort(appts.begin(), appts.end(), [](const Appt &a, const Appt &b) {
        const int ra = a.repeats() ? 0 : 1, rb = b.repeats() ? 0 : 1;
        if (ra != rb) return ra < rb;
        if (a.date.key() != b.date.key()) return a.date.key() < b.date.key();
        return a.start < b.start;
    });
    std::vector<std::string> recs;
    for (const Appt &a : appts) {
        std::string r;
        if (record(a, r)) recs.push_back(r);
        else c.skipped++;
    }

    // The header, as the Palm's own empty DatebookDB has it: version 0, an AppInfo of 280 zero
    // bytes (no categories in the Date Book; the week start comes from the system's Formats).
    const uint32_t n = recs.size();
    const uint32_t app_off = 78 + 8 * n + 2;
    uint32_t off = app_off + 280;
    std::string o = "DatebookDB";
    o.resize(32, '\0');
    be16(o, 0x0008); be16(o, 0);
    be32(o, palm_now); be32(o, palm_now);
    be32(o, 0); be32(o, 0); be32(o, app_off); be32(o, 0);
    o += "DATAdate";
    be32(o, 0); be32(o, 0); be16(o, n);
    for (uint32_t i = 0; i < n; i++) {
        be32(o, off);
        const uint32_t uid = 0x200000 + i + 1;
        o += '\0'; o += (char)(uid >> 16); o += (char)(uid >> 8); o += (char)uid;
        off += recs[i].size();
    }
    o.append(2 + 280, '\0');
    for (const std::string &r : recs) o += r;
    if (counts) *counts = c;
    return o;
}

uint32_t palm_datebook_hash(const std::string &pdb)
{
    uint32_t h = 2166136261u;
    for (size_t i = 0; i < pdb.size(); i++) {
        const unsigned char b = i >= 36 && i < 44 ? 0 : (unsigned char)pdb[i];  // creation and modification times
        h = (h ^ b) * 16777619u;
    }
    return h;
}

#endif
