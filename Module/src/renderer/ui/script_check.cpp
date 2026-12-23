#include "renderer/ui/script_check.hpp"

#include "Luau/BuiltinDefinitions.h"
#include "Luau/ConfigResolver.h"
#include "Luau/Error.h"
#include "Luau/FileResolver.h"
#include "Luau/Frontend.h"
#include "Luau/Parser.h"
#include "Luau/Predicate.h"
#include "Luau/Scope.h"
#include "Luau/TypeArena.h"
#include "Luau/TypeInfer.h"

#include <algorithm>
#include <array>
#include <cctype>
#include <condition_variable>
#include <mutex>
#include <optional>
#include <string_view>
#include <thread>
#include <tuple>
#include <unordered_set>

#ifdef _WIN32
#include <Windows.h>
#endif

LUAU_FASTINT(LuauTarjanChildLimit)

namespace module::core::graphics::ui::script_check
{
namespace
{
constexpr size_t kMaxTypedSource = 256 * 1024;
constexpr size_t kMaxProblems = 200;
constexpr size_t kMaxMessage = 600;
constexpr double kTimeLimitSeconds = 4.0;
constexpr const char* kModuleName = "script";

#include "roblox_types.inc"

constexpr std::array<std::string_view, 6> kUntypedGlobals = {"debug", "require", "script", "shared", "_G", "Drawing"};

const std::unordered_set<std::string>& luau_globals()
{
    static const std::unordered_set<std::string> names = {
        "assert", "bit32",  "buffer",       "collectgarbage", "coroutine", "error",  "gcinfo",   "getfenv",
        "getmetatable", "ipairs", "math",   "newproxy",       "next",      "os",     "pairs",    "pcall",
        "print",  "rawequal", "rawget",     "rawlen",         "rawset",    "select", "setfenv",  "setmetatable",
        "string", "table",  "tonumber",     "tostring",       "type",      "typeof", "unpack",   "utf8",
        "vector", "xpcall", "_VERSION"};
    return names;
}

bool is_identifier(const std::string& name)
{
    static const std::unordered_set<std::string> keywords = {
        "and", "break", "do",  "else", "elseif", "end",    "false", "for",  "function", "if",   "in",
        "local", "nil", "not", "or",   "repeat", "return", "then",  "true", "until",    "while"};
    if (name.empty() || std::isdigit(static_cast<unsigned char>(name[0])) || keywords.count(name))
        return false;
    return std::all_of(name.begin(), name.end(),
                       [](unsigned char c) { return c < 128 && (std::isalnum(c) || c == '_'); });
}

struct source_resolver final : Luau::FileResolver
{
    std::string source;

    std::optional<Luau::SourceCode> readSource(const Luau::ModuleName& name) override
    {
        if (name != kModuleName)
            return std::nullopt;
        return Luau::SourceCode{source, Luau::SourceCode::Script};
    }
};

Luau::LintOptions bug_lints()
{
    using warning = Luau::LintWarning;
    Luau::LintOptions options;
    options.warningMask = 0;
    for (const warning::Code code :
         {warning::Code_PlaceholderRead, warning::Code_UnreachableCode, warning::Code_ForRange,
          warning::Code_UnbalancedAssignment, warning::Code_DuplicateLocal, warning::Code_FormatString,
          warning::Code_TableLiteral, warning::Code_UninitializedLocal, warning::Code_DuplicateFunction,
          warning::Code_TableOperations, warning::Code_DuplicateCondition, warning::Code_MisleadingAndOr,
          warning::Code_IntegerParsing, warning::Code_ComparisonPrecedence})
        options.enableWarning(code);
    return options;
}

const Luau::ExternType* as_instance(Luau::TypeId type)
{
    const auto* object = Luau::get<Luau::ExternType>(Luau::follow(type));
    for (const auto* base = object; base;
         base = base->parent ? Luau::get<Luau::ExternType>(Luau::follow(*base->parent)) : nullptr)
        if (base->name == "Instance")
            return object;
    return nullptr;
}

std::optional<Luau::TypeId> find_class(Luau::GlobalTypes& globals, const std::string& name)
{
    const auto& bindings = globals.globalScope->exportedTypeBindings;
    const auto found = bindings.find(name);
    if (found == bindings.end() || !Luau::get<Luau::ExternType>(Luau::follow(found->second.type)))
        return std::nullopt;
    return found->second.type;
}

enum class class_lookup
{
    service,
    create,
    find,
    clone,
    is_a,
};

struct class_function final : Luau::MagicFunction
{
    Luau::GlobalTypes& globals;
    class_lookup kind;

    class_function(Luau::GlobalTypes& types, class_lookup lookup) : globals(types), kind(lookup) {}

    std::optional<Luau::WithPredicate<Luau::TypePackId>> handleOldSolver(
        Luau::TypeChecker& types, const Luau::ScopePtr& scope, const Luau::AstExprCall& call,
        Luau::WithPredicate<Luau::TypePackId>) override
    {
        Luau::TypeArena& arena = *types.currentModule->internalTypes;
        const auto* method = call.func->as<Luau::AstExprIndexName>();
        if (kind == class_lookup::clone)
        {
            if (!method || !call.self)
                return std::nullopt;
            const Luau::TypeId self = types.checkExpr(scope, *method->expr).type;
            if (!as_instance(self))
                return std::nullopt;
            return Luau::WithPredicate<Luau::TypePackId>{arena.addTypePack({self})};
        }

        const auto* literal = call.args.size > 0 ? call.args.data[0]->as<Luau::AstExprConstantString>() : nullptr;
        if (!literal)
            return std::nullopt;
        const std::string name(literal->value.data, literal->value.size);
        const auto type = find_class(globals, name);
        if (!type)
        {
            const char* what = kind == class_lookup::service ? "service" : "class";
            types.reportError(literal->location,
                              Luau::GenericError{std::string("Unknown ") + what + " '" + name + "'"});
            return std::nullopt;
        }
        if (kind == class_lookup::is_a)
        {
            const auto value = method ? Luau::tryGetLValue(*method->expr) : std::nullopt;
            if (!value)
                return std::nullopt;
            return Luau::WithPredicate<Luau::TypePackId>{arena.addTypePack({types.booleanType}),
                                                         {Luau::IsAPredicate{*value, call.location, *type}}};
        }
        const Luau::TypeId result =
            kind == class_lookup::find ? arena.addType(Luau::UnionType{{*type, types.nilType}}) : *type;
        return Luau::WithPredicate<Luau::TypePackId>{arena.addTypePack({result})};
    }

    bool infer(const Luau::MagicFunctionCallContext&) override
    {
        return false;
    }
};

size_t edit_distance(const std::string& a, const std::string& b)
{
    std::vector<std::vector<size_t>> cost(a.size() + 1, std::vector<size_t>(b.size() + 1));
    for (size_t i = 0; i <= a.size(); ++i)
        for (size_t j = 0; j <= b.size(); ++j)
        {
            if (i == 0 || j == 0)
            {
                cost[i][j] = i + j;
                continue;
            }
            const size_t changed = a[i - 1] == b[j - 1] ? 0 : 1;
            cost[i][j] = (std::min)({cost[i - 1][j] + 1, cost[i][j - 1] + 1, cost[i - 1][j - 1] + changed});
            if (i > 1 && j > 1 && a[i - 1] == b[j - 2] && a[i - 2] == b[j - 1])
                cost[i][j] = (std::min)(cost[i][j], cost[i - 2][j - 2] + 1);
        }
    return cost[a.size()][b.size()];
}

std::string similar_member(const Luau::ExternType* object, const std::string& key)
{
    if (key.size() < 5)
        return {};
    for (; object; object = object->parent ? Luau::get<Luau::ExternType>(Luau::follow(*object->parent)) : nullptr)
        for (const auto& [name, property] : object->props)
            if (name.size() >= 5 && name.size() <= key.size() + 1 && key.size() <= name.size() + 1 &&
                edit_distance(name, key) == 1)
                return name;
    return {};
}

struct checker
{
    source_resolver files;
    Luau::NullConfigResolver configs;
    Luau::Frontend frontend;
    bool globals_known = false;

    explicit checker(const std::vector<std::string>& known)
        : frontend(Luau::SolverMode::Old, &files, &configs), globals_known(!known.empty())
    {
        configs.defaultConfig.mode = Luau::Mode::Nonstrict;
        Luau::registerBuiltinGlobals(frontend, frontend.globals);

        std::string roblox;
        for (const std::string_view part : kRobloxTypes)
            roblox += part;
        load(roblox, "@roblox");
        add_class_functions();
        add_legacy_members();

        std::string environment;
        std::unordered_set<std::string> declared;
        const auto declare_any = [&](const std::string& name)
        {
            if (is_identifier(name) && declared.insert(name).second)
                environment += "declare " + name + ": any\n";
        };
        for (const std::string_view name : kUntypedGlobals)
            declare_any(std::string(name));
        for (const std::string& name : known)
            if (!luau_globals().count(name) && !Luau::tryGetGlobalBinding(frontend.globals, name))
                declare_any(name);
        load(environment, "@environment");
        Luau::freeze(frontend.globals.globalTypes);
    }

    void load(const std::string& source, const char* package)
    {
        const int limit = FInt::LuauTarjanChildLimit.value;
        FInt::LuauTarjanChildLimit.value = 0;
        const auto loaded =
            frontend.loadDefinitionFile(frontend.globals, frontend.globals.globalScope, source, package, false);
        FInt::LuauTarjanChildLimit.value = limit;
        if (loaded.success)
            return;
        definitions_error = std::string("Type definitions failed to load: ") + package;
        globals_known = false;
    }

    Luau::ExternType* class_named(const std::string& name)
    {
        const auto type = find_class(frontend.globals, name);
        return type ? Luau::getMutable<Luau::ExternType>(Luau::follow(*type)) : nullptr;
    }

    void attach(Luau::Property& property, class_lookup kind)
    {
        if (property.readTy)
            Luau::attachMagicFunction(*property.readTy, std::make_shared<class_function>(frontend.globals, kind));
    }

    void add_class_functions()
    {
        const std::tuple<const char*, const char*, class_lookup> methods[] = {
            {"ServiceProvider", "GetService", class_lookup::service},
            {"ServiceProvider", "FindService", class_lookup::service},
            {"Instance", "FindFirstChildOfClass", class_lookup::find},
            {"Instance", "FindFirstChildWhichIsA", class_lookup::find},
            {"Instance", "FindFirstAncestorOfClass", class_lookup::find},
            {"Instance", "FindFirstAncestorWhichIsA", class_lookup::find},
            {"Instance", "Clone", class_lookup::clone},
            {"Object", "IsA", class_lookup::is_a}};
        for (const auto& [owner, method, kind] : methods)
            if (auto* type = class_named(owner))
                if (const auto found = type->props.find(method); found != type->props.end())
                    attach(found->second, kind);

        if (const auto binding = Luau::tryGetGlobalBinding(frontend.globals, "Instance"))
            if (auto* library = Luau::getMutable<Luau::TableType>(Luau::follow(binding->typeId)))
                if (const auto found = library->props.find("new"); found != library->props.end())
                    attach(found->second, class_lookup::create);

        if (auto* game = class_named("DataModel"))
            for (const std::string_view service : kRobloxServices)
            {
                const std::string name(service);
                if (const auto type = find_class(frontend.globals, name); type && !game->props.count(name))
                    game->props[name] = Luau::Property::readonly(*type);
            }
    }

    void add_legacy_members()
    {
        const std::tuple<const char*, const char*, const char*> aliases[] = {
            {"Vector3", "x", "X"},           {"Vector3", "y", "Y"},
            {"Vector3", "z", "Z"},           {"Vector3", "magnitude", "Magnitude"},
            {"Vector3", "unit", "Unit"},     {"Vector2", "x", "X"},
            {"Vector2", "y", "Y"},           {"Vector2", "magnitude", "Magnitude"},
            {"Vector2", "unit", "Unit"},     {"Color3", "r", "R"},
            {"Color3", "g", "G"},            {"Color3", "b", "B"},
            {"CFrame", "x", "X"},            {"CFrame", "y", "Y"},
            {"CFrame", "z", "Z"},            {"CFrame", "p", "Position"},
            {"CFrame", "lookVector", "LookVector"}, {"CFrame", "rightVector", "RightVector"},
            {"CFrame", "upVector", "UpVector"}};
        for (const auto& [owner, alias, target] : aliases)
            if (auto* type = class_named(owner))
                if (const auto found = type->props.find(target); found != type->props.end() && !type->props.count(alias))
                    type->props[alias] = Luau::Property(found->second);
    }

    std::string definitions_error;
};

void add_problem(report& out, const Luau::Location& where, severity level, std::string message)
{
    out.problems.push_back({static_cast<int>(where.begin.line), static_cast<int>(where.begin.column), level,
                            std::move(message)});
}

void finish(report& out)
{
    std::stable_sort(out.problems.begin(), out.problems.end(),
                     [](const problem& a, const problem& b)
                     { return a.line != b.line ? a.line < b.line : a.column < b.column; });
    out.problems.erase(std::unique(out.problems.begin(), out.problems.end(),
                                   [](const problem& a, const problem& b)
                                   { return a.line == b.line && a.column == b.column && a.message == b.message; }),
                       out.problems.end());
    if (out.problems.size() > kMaxProblems)
    {
        out.problems.resize(kMaxProblems);
        out.note = "Showing the first " + std::to_string(kMaxProblems) + " problems";
    }
}

bool parse_only(const std::string& source, report& out)
{
    Luau::Allocator allocator;
    Luau::AstNameTable names(allocator);
    const Luau::ParseResult parsed = Luau::Parser::parse(source.data(), source.size(), names, allocator, {});
    for (const Luau::ParseError& error : parsed.errors)
        add_problem(out, error.getLocation(), severity::error, error.getMessage());
    return parsed.errors.empty();
}

std::string readable(std::string text)
{
    constexpr std::string_view suffix = "_INTERNAL";
    for (size_t end = text.find(suffix); end != std::string::npos; end = text.find(suffix, end))
    {
        text.erase(end, suffix.size());
        const size_t start = text.rfind("Enum", end);
        if (start != std::string::npos && start + 4 < end)
            text.insert(start + 4, ".");
    }
    return text;
}

void check_types(checker& state, const std::string& source, report& out)
{
    state.files.source = source;
    state.frontend.markDirty(kModuleName);

    Luau::FrontendOptions options;
    options.runLintChecks = true;
    options.enabledLintWarnings = bug_lints();
    options.moduleTimeLimitSec = kTimeLimitSeconds;
    const Luau::CheckResult result = state.frontend.check(kModuleName, options);

    const Luau::SourceModule* module_source = state.frontend.getSourceModule(kModuleName);
    const bool nonstrict = !module_source || module_source->mode != Luau::Mode::Strict;
    for (const Luau::TypeError& error : result.errors)
    {
        severity level = severity::error;
        if (const auto* unknown = Luau::get_if<Luau::UnknownSymbol>(&error.data))
        {
            if (unknown->context != Luau::UnknownSymbol::Type)
            {
                if (!state.globals_known)
                    continue;
                level = severity::warning;
            }
        }
        else if (nonstrict && Luau::get_if<Luau::OptionalValueAccess>(&error.data))
            continue;

        const Luau::ExternType* instance = nullptr;
        std::string key;
        if (const auto* missing = Luau::get_if<Luau::UnknownProperty>(&error.data))
        {
            instance = as_instance(missing->table);
            key = missing->key;
        }
        else if (const auto* alike = Luau::get_if<Luau::UnknownPropButFoundLikeProp>(&error.data))
        {
            instance = as_instance(alike->table);
            key = alike->key;
        }
        if (instance)
        {
            const std::string close = similar_member(instance, key);
            if (!close.empty())
                add_problem(out, error.location, severity::warning,
                            "'" + key + "' is not a member of " + instance->name + ", did you mean '" + close + "'?");
            continue;
        }
        std::string message =
            readable(Luau::toString(error, Luau::TypeErrorToStringOptions{state.frontend.fileResolver}));
        if (!key.empty() && message.size() > 200)
            message = "Key '" + key + "' not found";
        else if (message.size() > kMaxMessage)
            message = message.substr(0, kMaxMessage) + "...";
        add_problem(out, error.location, level, std::move(message));
    }
    for (const auto* list : {&result.lintResult.errors, &result.lintResult.warnings})
        for (const Luau::LintWarning& lint : *list)
            add_problem(out, lint.location, severity::warning, lint.text);
    if (!result.timeoutHits.empty())
        out.note = "Type check timed out, results are partial";
    else if (!state.definitions_error.empty())
        out.note = state.definitions_error;
}

struct shared_state
{
    std::mutex mutex;
    std::condition_variable wake;
    bool started = false;
    bool pending = false;
    uint64_t tab = 0;
    uint64_t revision = 0;
    std::string source;
    std::vector<std::string> known;
    uint64_t known_version = 0;
    std::shared_ptr<const report> latest;
};

shared_state& shared()
{
    static shared_state* state = new shared_state;
    return *state;
}

report run_check(std::unique_ptr<checker>& state, const std::vector<std::string>& known, const std::string& source)
{
    report out;
    try
    {
        if (parse_only(source, out))
        {
            if (source.size() > kMaxTypedSource)
                out.note = "Large script, checked for syntax only";
            else
            {
                if (!state)
                    state = std::make_unique<checker>(known);
                check_types(*state, source, out);
            }
        }
    }
    catch (const std::exception& error)
    {
        state.reset();
        out.note = std::string("Type checker stopped: ") + error.what();
    }
    finish(out);
    return out;
}

void worker_loop()
{
    shared_state& s = shared();
    std::unique_ptr<checker> state;
    uint64_t state_version = 0;
    for (;;)
    {
        std::string source;
        std::vector<std::string> known;
        uint64_t tab = 0;
        uint64_t revision = 0;
        {
            std::unique_lock<std::mutex> lock(s.mutex);
            s.wake.wait(lock, [&] { return s.pending; });
            s.pending = false;
            source = std::move(s.source);
            tab = s.tab;
            revision = s.revision;
            if (state_version != s.known_version)
            {
                state.reset();
                state_version = s.known_version;
            }
            if (!state)
                known = s.known;
        }
        auto result = std::make_shared<report>(run_check(state, known, source));
        result->tab = tab;
        result->revision = revision;
        std::lock_guard<std::mutex> lock(s.mutex);
        s.latest = std::move(result);
    }
}

#ifdef _WIN32
DWORD WINAPI worker_entry(void*)
{
    worker_loop();
    return 0;
}

bool start_worker()
{
    constexpr SIZE_T stack_size = 8 * 1024 * 1024;
    const HANDLE thread =
        CreateThread(nullptr, stack_size, &worker_entry, nullptr, STACK_SIZE_PARAM_IS_A_RESERVATION, nullptr);
    if (!thread)
        return false;
    SetThreadPriority(thread, THREAD_PRIORITY_BELOW_NORMAL);
    CloseHandle(thread);
    return true;
}
#else
bool start_worker()
{
    try
    {
        std::thread(worker_loop).detach();
        return true;
    }
    catch (const std::exception&)
    {
        return false;
    }
}
#endif
}

void submit(uint64_t tab, uint64_t revision, std::string source)
{
    shared_state& s = shared();
    std::lock_guard<std::mutex> lock(s.mutex);
    s.source = std::move(source);
    s.tab = tab;
    s.revision = revision;
    s.pending = true;
    if (!s.started)
        s.started = start_worker();
    s.wake.notify_one();
}

std::shared_ptr<const report> latest()
{
    shared_state& s = shared();
    std::lock_guard<std::mutex> lock(s.mutex);
    return s.latest;
}

uint64_t globals_version()
{
    shared_state& s = shared();
    std::lock_guard<std::mutex> lock(s.mutex);
    return s.known_version;
}

void set_known_globals(std::vector<std::string> names)
{
    std::sort(names.begin(), names.end());
    names.erase(std::unique(names.begin(), names.end()), names.end());
    shared_state& s = shared();
    std::lock_guard<std::mutex> lock(s.mutex);
    if (s.known == names)
        return;
    s.known = std::move(names);
    ++s.known_version;
}

report check_now(const std::string& source)
{
    std::vector<std::string> known;
    {
        shared_state& s = shared();
        std::lock_guard<std::mutex> lock(s.mutex);
        known = s.known;
    }
    std::unique_ptr<checker> state;
    return run_check(state, known, source);
}
}
