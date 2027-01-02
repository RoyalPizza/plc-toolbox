#include "tag_list.hpp"

#include "log.hpp"
#include "plc.hpp"

#include <ctype.h>
#include <string.h>

#include <algorithm>

#define MAX_WORDS 8
#define MAX_DEPTH 6      // of structures in structures
#define MAX_MEMBERS 4000 // worked out for one structure
#define MEMBERS_A_TAG 30 // of one tag among the suggestions
#define MAX_CANDIDATES 200000
#define TICKS_A_PASS 4 // answers taken in one pass of the loop

static std::vector<TagList*> lists;

// Where in a tag a typed name has got to.
struct TagPlace
{
    BulkListed what;
    std::string name; // so far, as the PLC spells it
    std::string rest; // what comes after the last dot, when it is no member yet
    bool partial = false;
    bool bit = false;
    bool packed = false; // an element of a BOOL array
    TagKnown known = TagKnown::GOOD;
    std::string note;
};

struct Candidate
{
    int score;
    int tag;
    int member; // or -1 for the tag itself
};

// ---------------------------------------------------------------------------
//  Loading.
// ---------------------------------------------------------------------------

static std::string to_lower(std::string text)
{
    for (char& c : text)
    {
        c = (char)tolower((unsigned char)c);
    }
    return text;
}

static TagList* find_list(const char* address)
{
    for (TagList* list : lists)
    {
        if (list->address == address)
        {
            return list;
        }
    }
    return nullptr;
}

const TagList* tag_list_find(const char* address)
{
    return find_list(address);
}

void tag_list_load(const char* address)
{
    TagList* list = find_list(address);
    if (list == nullptr)
    {
        list = new TagList;
        list->address = address;
        lists.push_back(list);
    }
    if (list->lister == nullptr)
    {
        list->lister = bulk_lister_create(address);
        list->stopping = false;
        list->started_ms = plc_monotonic_ms();
        list->error.clear();
    }
}

void tag_list_stop(const char* address)
{
    TagList* list = find_list(address);
    if (list != nullptr && list->lister != nullptr)
    {
        bulk_lister_cancel(list->lister);
        list->stopping = true;
    }
}

static void take_over(TagList* list)
{
    list->tags = std::move(bulk_lister_tags(list->lister));
    list->structures = std::move(bulk_lister_structures(list->lister));
    list->members.assign(list->structures.size(), std::vector<TagMember>());
    list->loaded_ms = plc_wall_ms();
    list->lower.clear();
    list->by_name.clear();
    list->lower.reserve(list->tags.size());
    list->by_name.reserve(list->tags.size());
    for (size_t i = 0; i < list->tags.size(); i++)
    {
        list->lower.push_back(to_lower(list->tags[i].name));
        list->by_name.emplace(list->lower.back(), (int)i);
    }
    log_info("%d tags listed in %d ms", (int)list->tags.size(),
             (int)(plc_monotonic_ms() - list->started_ms));
}

bool tag_lists_tick()
{
    bool loading = false;
    for (TagList* list : lists)
    {
        for (int i = 0; i < TICKS_A_PASS && list->lister != nullptr; i++)
        {
            if (bulk_lister_tick(list->lister))
            {
                continue;
            }
            list->error = list->stopping ? "" : bulk_lister_error(list->lister);
            if (bulk_lister_error(list->lister).empty())
            {
                take_over(list);
            }
            else if (!list->error.empty())
            {
                log_error("can't load the tags: %s", list->error.c_str());
            }
            bulk_lister_destroy(list->lister);
            list->lister = nullptr;
        }
        loading = loading || list->lister != nullptr;
    }
    return loading;
}

void tag_lists_close()
{
    for (TagList* list : lists)
    {
        bulk_lister_destroy(list->lister);
        delete list;
    }
    lists.clear();
}

// ---------------------------------------------------------------------------
//  What a name is.
// ---------------------------------------------------------------------------

std::string tag_list_key(const char* name)
{
    std::string key = to_lower(name);
    if (!key.empty() && key[0] == '\\' && key.find('.') != std::string::npos)
    {
        key = "program:" + key.substr(1);
    }
    return key;
}

static std::string type_text(const BulkListed& what)
{
    std::string text = what.type;
    for (int d = 0; d < 3 && what.dimensions[d] > 0; d++)
    {
        text += (d == 0 ? "[" : ",") + std::to_string(what.dimensions[d]);
    }
    return what.dimensions[0] > 0 ? text + "]" : text;
}

static TagMatch make_match(const std::string& name, const BulkListed& what)
{
    TagMatch match;
    match.name = name;
    match.type = type_text(what);
    match.next = what.dimensions[0] > 0 ? '[' : what.structure >= 0 ? '.' : (char)0;
    match.tag_type = match.next == 0 ? what.tag_type : -1;
    return match;
}

static void place_is(TagPlace* place, TagKnown known, const std::string& note)
{
    place->known = known;
    place->note = note;
}

// "[3]" or "[1,2]" from at on. False when nothing more can be made of the name.
static bool step_index(TagPlace* place, const std::string& text, size_t* at)
{
    int count = 0;
    while (count < 3 && place->what.dimensions[count] > 0)
    {
        count++;
    }
    if (count == 0)
    {
        place_is(place, TagKnown::WRONG, "It is not an array.");
        return false;
    }
    std::string sizes;
    for (int d = 0; d < count; d++)
    {
        sizes += (d == 0 ? "" : ", ") + std::string("0 to ") +
                 std::to_string(place->what.dimensions[d] - 1);
    }

    size_t end = text.find(']', *at);
    std::string index = text.substr(*at, end == std::string::npos ? end : end + 1 - *at);
    int given = 0;
    bool in_range = true;
    size_t i = 1;
    while (i < index.size() && isdigit((unsigned char)index[i]))
    {
        int64_t number = 0;
        for (; i < index.size() && isdigit((unsigned char)index[i]); i++)
        {
            number = std::min<int64_t>(number * 10 + (index[i] - '0'), INT32_MAX);
        }
        in_range = in_range && given < count && number < place->what.dimensions[given];
        given++;
        i += i < index.size() && index[i] == ',' ? 1 : 0;
    }
    if (end == std::string::npos)
    {
        place->partial = true;
        place_is(place, TagKnown::WRONG,
                 in_range ? "Type the index: " + sizes + ", then ]"
                          : "There is no such element: " + sizes);
        return false;
    }
    if (given != count || i + 1 != index.size())
    {
        place_is(place, TagKnown::WRONG, "Its index should be " + sizes);
        return false;
    }
    place->name += index;
    place->packed = place->what.structure < 0 && place->what.type == "BOOL";
    memset(place->what.dimensions, 0, sizeof(place->what.dimensions));
    *at = end + 1;
    if (!in_range)
    {
        place_is(place, TagKnown::DOUBTFUL, "There is no such element: " + sizes);
    }
    return true;
}

static bool step_member(const TagList* list, TagPlace* place, const std::string& text, size_t* at)
{
    size_t end = text.find_first_of(".[", *at + 1);
    std::string part = text.substr(*at + 1, end == std::string::npos ? end : end - *at - 1);
    if (place->what.dimensions[0] > 0)
    {
        place_is(place, TagKnown::WRONG, "It is an array: type [ and an index first.");
        return false;
    }
    if (place->what.structure >= 0)
    {
        std::string wanted = to_lower(part);
        for (const BulkListed& member : list->structures[place->what.structure].members)
        {
            if (to_lower(member.name) == wanted)
            {
                place->name += "." + member.name;
                BulkListed what = member; // the one it is in goes away with the next line
                place->what = what;
                *at = end == std::string::npos ? text.size() : end;
                return true;
            }
        }
        place->rest = part;
        place->partial = end == std::string::npos;
        place->name += ".";
        place_is(place, TagKnown::DOUBTFUL,
                 part.empty() ? "" : "There is no '" + part + "' in " + place->what.type + ".");
        place->known = part.empty() ? TagKnown::WRONG : place->known;
        return false;
    }
    bool number = !part.empty() && part.find_first_not_of("0123456789") == std::string::npos;
    place->bit = number && end == std::string::npos;
    place_is(place, TagKnown::WRONG,
             number ? "Suii can't trend one bit of a number. Trend the whole " + place->what.type +
                          "."
                    : place->what.type + " has nothing inside.");
    return false;
}

// Follows a name into the list. False when its first part is not there.
static bool find_place(const TagList* list, const std::string& typed, TagPlace* place)
{
    std::string text = typed;
    if (!text.empty() && text[0] == '\\' && text.find('.') != std::string::npos)
    {
        text = "Program:" + text.substr(1);
    }
    size_t start = 0;
    if (to_lower(text.substr(0, 8)) == "program:")
    {
        size_t dot = text.find('.');
        start = dot == std::string::npos ? text.size() : dot + 1;
    }
    size_t at = std::min(text.find_first_of(".[", start), text.size());
    auto found = list->by_name.find(to_lower(text.substr(0, at)));
    if (found == list->by_name.end())
    {
        return false;
    }
    place->what = list->tags[found->second];
    place->name = place->what.name;
    while (at < text.size())
    {
        bool going = text[at] == '['   ? step_index(place, text, &at)
                     : text[at] == '.' ? step_member(list, place, text, &at)
                                       : false;
        if (!going)
        {
            if (place->note.empty() && place->known == TagKnown::GOOD)
            {
                place_is(place, TagKnown::WRONG, "That name makes no sense.");
            }
            return true;
        }
    }
    return true;
}

// Of a name that was followed to its end: whether it can be trended.
static void judge(const TagPlace& place, TagSearch* search)
{
    const BulkListed& what = place.what;
    search->known = place.known;
    search->note = place.note;
    search->type = type_text(what);
    if (place.partial || place.known == TagKnown::WRONG || !place.rest.empty())
    {
        return;
    }
    if (what.dimensions[0] > 0)
    {
        search->known = TagKnown::WRONG;
        search->note = "It is an array. Type [ to choose one of its elements.";
    }
    else if (what.structure >= 0)
    {
        search->known = TagKnown::WRONG;
        search->note = what.is_udt ? "It holds several values. Type a dot to choose one."
                                   : "Suii can't trend text.";
    }
    else if (place.packed)
    {
        search->known = TagKnown::DOUBTFUL;
        search->note = "Suii can't read one BOOL of an array yet.";
    }
    else if (what.tag_type < 0)
    {
        search->known = TagKnown::WRONG;
        search->note = "Suii can't trend " + what.type + ".";
    }
    else
    {
        search->tag_type = what.tag_type;
    }
}

// ---------------------------------------------------------------------------
//  Searching. Every word typed has to be somewhere in the name.
// ---------------------------------------------------------------------------

// Where a word is in a name: the start is best, then the start of a part of it. -1 if nowhere.
static int word_score(const std::string& name, const std::string& lower, const std::string& word)
{
    int best = -1;
    for (size_t at = lower.find(word); at != std::string::npos; at = lower.find(word, at + 1))
    {
        bool part = at == 0 || !isalnum((unsigned char)name[at - 1]) ||
                    (isupper((unsigned char)name[at]) && !isupper((unsigned char)name[at - 1])) ||
                    (isdigit((unsigned char)name[at]) && !isdigit((unsigned char)name[at - 1]));
        int score = at == 0 ? 0 : part ? 40 : 100;
        best = best < 0 ? score : std::min(best, score);
        if (best <= 40)
        {
            break;
        }
    }
    return best;
}

static std::vector<std::string> split_words(const std::string& text)
{
    std::vector<std::string> words;
    size_t at = 0;
    while (at < text.size() && words.size() < MAX_WORDS)
    {
        size_t end = std::min(text.find_first_of(" .\t", at), text.size());
        if (end > at)
        {
            words.push_back(to_lower(text.substr(at, end - at)));
        }
        at = end + 1;
    }
    return words;
}

static void add_members(const TagList* list, int structure, const std::string& prefix, int depth,
                        std::vector<TagMember>* out)
{
    for (const BulkListed& member : list->structures[structure].members)
    {
        if (out->size() >= MAX_MEMBERS)
        {
            return;
        }
        std::string path = prefix + member.name;
        out->push_back({ path, to_lower(path), member });
        bool plain = member.dimensions[0] == 0 && member.structure >= 0;
        if (plain && depth < MAX_DEPTH && !list->structures[member.structure].is_text)
        {
            add_members(list, member.structure, path + ".", depth + 1, out);
        }
    }
}

// Every member, those of structures inside it too. Arrays are not gone into: which element is
// for the person to say.
static const std::vector<TagMember>& members_of(const TagList* list, int structure)
{
    std::vector<TagMember>& members = const_cast<TagList*>(list)->members[structure];
    if (members.empty())
    {
        add_members(list, structure, "", 0, &members);
    }
    return members;
}

// Numbers by their size: Line3 before Line100.
static int compare_names(const std::string& a, const std::string& b)
{
    size_t i = 0;
    size_t j = 0;
    while (i < a.size() && j < b.size())
    {
        size_t a_end = i;
        size_t b_end = j;
        while (a_end < a.size() && isdigit((unsigned char)a[a_end]))
        {
            a_end++;
        }
        while (b_end < b.size() && isdigit((unsigned char)b[b_end]))
        {
            b_end++;
        }
        if (a_end > i && b_end > j && a_end - i != b_end - j)
        {
            return a_end - i < b_end - j ? -1 : 1;
        }
        if (a[i] != b[j])
        {
            return (unsigned char)a[i] < (unsigned char)b[j] ? -1 : 1;
        }
        i++;
        j++;
    }
    return (i < a.size()) - (j < b.size());
}

static bool is_better(const TagList* list, const Candidate& a, const Candidate& b)
{
    if (a.score != b.score)
    {
        return a.score < b.score;
    }
    if (a.tag != b.tag)
    {
        return compare_names(list->lower[a.tag], list->lower[b.tag]) < 0;
    }
    return a.member < b.member;
}

// The members that have the words the tag's own name lacks, for each set of those words: most
// tags of one type lack the same ones.
struct MemberHits
{
    int structure;
    unsigned missing;
    std::vector<Candidate> hits; // tag is not used
};

static const std::vector<Candidate>& member_hits(const TagList* list,
                                                 const std::vector<std::string>& words,
                                                 int structure, unsigned missing,
                                                 std::vector<MemberHits>* known)
{
    for (const MemberHits& hits : *known)
    {
        if (hits.structure == structure && hits.missing == missing)
        {
            return hits.hits;
        }
    }
    MemberHits hits = { structure, missing, {} };
    const std::vector<TagMember>& members = members_of(list, structure);
    for (size_t m = 0; m < members.size() && hits.hits.size() < MEMBERS_A_TAG; m++)
    {
        int score = 0;
        for (size_t w = 0; w < words.size() && score >= 0; w++)
        {
            if (missing >> w & 1)
            {
                int one = word_score(members[m].path, members[m].lower, words[w]);
                score = one < 0 ? -1 : score + one;
            }
        }
        if (score >= 0)
        {
            hits.hits.push_back({ score + (int)members[m].path.size() / 4, 0, (int)m });
        }
    }
    known->push_back(hits);
    return known->back().hits;
}

static void search_tags(const TagList* list, const std::string& text, TagSearch* search)
{
    std::vector<std::string> words = split_words(text);
    unsigned all = (1u << words.size()) - 1;
    std::vector<MemberHits> known;
    std::vector<Candidate> candidates;
    for (int i = 0; i < (int)list->tags.size() && candidates.size() < MAX_CANDIDATES; i++)
    {
        unsigned missing = 0;
        int score = (int)list->lower[i].size() / 4;
        for (size_t w = 0; w < words.size(); w++)
        {
            int one = word_score(list->tags[i].name, list->lower[i], words[w]);
            missing |= one < 0 ? 1u << w : 0;
            score += one < 0 ? 0 : one;
        }
        if (missing == 0)
        {
            candidates.push_back({ score, i, -1 });
            continue;
        }
        const BulkListed& tag = list->tags[i];
        if (tag.structure < 0 || list->structures[tag.structure].is_text)
        {
            continue;
        }
        score += missing == all ? 400 : 60; // only inside: after those whose own name has it
        for (const Candidate& hit : member_hits(list, words, tag.structure, missing, &known))
        {
            bool array = tag.dimensions[0] > 0; // the array itself: which element is not known
            candidates.push_back({ score + hit.score, i, array ? -1 : hit.member });
            if (array)
            {
                break;
            }
        }
    }

    search->found = (int)candidates.size();
    size_t shown = std::min(candidates.size(), (size_t)TAG_MATCHES_MAX);
    std::partial_sort(candidates.begin(), candidates.begin() + shown, candidates.end(),
                      [list](const Candidate& a, const Candidate& b)
                      { return is_better(list, a, b); });
    for (size_t i = 0; i < shown; i++)
    {
        const BulkListed& tag = list->tags[candidates[i].tag];
        if (candidates[i].member < 0)
        {
            search->matches.push_back(make_match(tag.name, tag));
            continue;
        }
        const TagMember& member = members_of(list, tag.structure)[candidates[i].member];
        search->matches.push_back(make_match(tag.name + "." + member.path, member.what));
    }
}

// What can follow the dot: everything, in the PLC's order, until something is typed.
static void search_members(const TagList* list, const TagPlace& place, TagSearch* search)
{
    std::vector<std::string> words = split_words(place.rest);
    std::vector<std::pair<int, TagMatch>> found;
    for (const TagMember& member : members_of(list, place.what.structure))
    {
        int score = words.empty() && member.path.find('.') != std::string::npos ? -1 : 0;
        for (size_t w = 0; w < words.size() && score >= 0; w++)
        {
            int one = word_score(member.path, member.lower, words[w]);
            score = one < 0 ? -1 : score + one + (int)member.path.size() / 4;
        }
        if (score >= 0)
        {
            found.push_back({ score, make_match(place.name + member.path, member.what) });
        }
    }
    std::stable_sort(found.begin(), found.end(),
                     [](const auto& a, const auto& b) { return a.first < b.first; });
    search->found = (int)found.size();
    for (size_t i = 0; i < found.size() && i < TAG_MATCHES_MAX; i++)
    {
        search->matches.push_back(found[i].second);
    }
}

void tag_list_search(const TagList* list, const char* text, TagSearch* search)
{
    *search = TagSearch();
    std::string typed = text;
    size_t start = std::min(typed.find_first_not_of(" \t"), typed.size());
    size_t end = typed.find_last_not_of(" \t");
    typed = start < typed.size() ? typed.substr(start, end + 1 - start) : "";

    TagPlace place;
    bool listed = !typed.empty() && find_place(list, typed, &place);
    if (listed)
    {
        judge(place, search);
    }
    if (listed && place.partial && place.what.structure >= 0 && place.what.dimensions[0] == 0)
    {
        search_members(list, place, search);
    }
    else if (!listed || place.name.size() == typed.size())
    {
        search_tags(list, typed[0] == '\\' ? tag_list_key(typed.c_str()) : typed, search);
    }
}
