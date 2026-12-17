// apex cook: incremental asset cooking.
//
//   apex cook [dir] [--cache dir] [--strict] [--force] [--watch] [--json]
//
// Exit code 0 when every asset cooked (or was already up to date), 1 on any
// asset error, 2 on a usage error.

#include "tools/commands.h"
#include "tools/cli.h"

#include <chrono>
#include <cstdio>
#include <string>
#include <thread>

#include "assets/asset_error.h"
#include "assets/cooker.h"
#include "assets/hot_reload.h"
#include "assets/io.h"

namespace apex::tools {

void printCookUsage()
{
    std::printf(
        "usage: apex cook [dir] [--cache dir] [--strict] [--force] [--watch] [--json]\n"
        "\n"
        "  dir          source directory to cook (default: assets)\n"
        "  --source dir same as the positional directory\n"
        "  --cache dir  cooked output directory (default: .apex-cache)\n"
        "  --strict     fail instead of writing a placeholder on bad input\n"
        "  --force      recook every asset, ignoring cache hits\n"
        "  --watch      keep running and recook changed sources\n"
        "  --verbose    print each cooked file\n"
        "  --json       print a machine-readable report\n");
}

namespace {

void printReport(const apex::assets::CookReport &report, bool json)
{
    if (json) {
        std::printf("{\"ok\":%s,\"command\":\"cook\",\"total\":%u,\"cooked\":%u,"
                    "\"skipped\":%u,\"failed\":%u,\"placeholders\":%u,\"files\":[",
                    report.failed == 0u ? "true" : "false", report.total, report.cooked,
                    report.skipped, report.failed, report.placeholders);
        for (std::size_t i = 0; i < report.files.size(); ++i) {
            const apex::assets::CookFileResult &file = report.files[i];
            if (i > 0) {
                std::printf(",");
            }
            const char *status = file.skipped ? "skipped"
                                 : file.ok     ? "cooked"
                                 : file.placeholder ? "placeholder"
                                                     : "failed";
            std::printf("{\"source\":\"%s\",\"product\":\"%s\",\"status\":\"%s\","
                        "\"error\":\"%s\",\"message\":\"%s\"}",
                        jsonEscape(file.source).c_str(), jsonEscape(file.product).c_str(),
                        status, apex::assets::assetErrorCodeName(file.error.code),
                        jsonEscape(file.error.message).c_str());
        }
        std::printf("]}\n");
        std::fflush(stdout);
        return;
    }

    std::printf("apex cook: %u cooked, %u skipped, %u failed\n", report.cooked, report.skipped,
                report.failed);
    for (const apex::assets::CookFileResult &file : report.files) {
        if (file.ok && file.skipped) {
            std::printf("  skip   %s -> %s\n", file.source.c_str(), file.product.c_str());
        } else if (file.ok) {
            std::printf("  cook   %s -> %s\n", file.source.c_str(), file.product.c_str());
        } else {
            std::printf("  error  %s: %s: %s", file.source.c_str(),
                        apex::assets::assetErrorCodeName(file.error.code),
                        file.error.message);
            if (file.error.file[0] != '\0' && file.error.file != file.source) {
                std::printf(" (%s", file.error.file);
                if (file.error.line > 0) {
                    std::printf(":%u", file.error.line);
                    if (file.error.column > 0) {
                        std::printf(":%u", file.error.column);
                    }
                }
                std::printf(")");
            } else if (file.error.line > 0) {
                std::printf(" (line %u", file.error.line);
                if (file.error.column > 0) {
                    std::printf(", column %u", file.error.column);
                }
                std::printf(")");
            }
            std::printf("\n");
            if (file.placeholder) {
                std::printf("         placeholder written: %s\n", file.product.c_str());
            }
        }
    }
}

void reloadCallback(void *user, const char *source, const char *product)
{
    (void)user;
    std::printf("reload %s -> %s\n", source, product);
    std::fflush(stdout);
}

} // namespace

int runCook(const std::vector<std::string> &args)
{
    const std::vector<OptionSpec> specs = {
        {"--cache", 0, true}, {"--source", 0, true}, {"--strict", 0, false},
        {"--force", 0, false}, {"--watch", 0, false}, {"--verbose", 0, false},
    };
    ParsedArgs parsed;
    std::string parseError;
    if (!parseArgs(args, specs, parsed, parseError)) {
        return failCommand("cook", parsed.json, kExitUsage, parseError);
    }
    if (parsed.help) {
        printCookUsage();
        return kExitOk;
    }
    if (parsed.positionals.size() > 1u) {
        return failCommand("cook", parsed.json, kExitUsage,
                           "un seul dossier source attendu");
    }
    apex::assets::CookOptions options;
    std::string sourceDir = "assets";
    if (parsed.has("--source")) {
        sourceDir = parsed.value("--source");
    }
    if (!parsed.positionals.empty()) {
        sourceDir = parsed.positionals[0];
    }
    if (parsed.has("--cache")) {
        options.cacheDir = parsed.value("--cache");
    }
    options.strict = parsed.has("--strict");
    options.force = parsed.has("--force");
    options.verbose = parsed.has("--verbose");
    const bool json = parsed.json;
    const bool watch = parsed.has("--watch");

    if (!apex::assets::directoryExists(sourceDir.c_str())) {
        return failCommand("cook", json, kExitFailure,
                           "source directory not found: " + sourceDir);
    }

    if (watch) {
        apex::assets::CookOptions watchOptions = options;
        watchOptions.force = false;
        apex::assets::HotReloader reloader;
        if (!reloader.init(sourceDir.c_str(), watchOptions)) {
            return failCommand("cook", json, kExitFailure, "cannot watch " + sourceDir);
        }
        reloader.setInterval(0.0f);
        reloader.setCallback(reloadCallback, nullptr);
        apex::assets::CookReport report = reloader.cooker().cookDirectory(sourceDir.c_str());
        printReport(report, json);
        std::fflush(stdout);
        for (;;) {
            const apex::u32 reloaded = reloader.poll();
            if (reloaded > 0 && json) {
                printReport(reloader.lastReport(), true);
                std::fflush(stdout);
            }
            std::this_thread::sleep_for(std::chrono::milliseconds(200));
        }
    }

    apex::assets::Cooker cooker;
    if (!cooker.init(sourceDir.c_str(), options)) {
        return failCommand("cook", json, kExitFailure, "cannot initialise cache");
    }
    const apex::assets::CookReport report = cooker.cookDirectory(sourceDir.c_str());
    printReport(report, json);
    return report.failed > 0 ? kExitFailure : kExitOk;
}

} // namespace apex::tools
