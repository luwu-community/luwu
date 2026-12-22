// This file is part of the Luwu programming language and is licensed under MIT License; see LICENSE.txt for details
#include "Luau/VfsNavigator.h"

#include "Luau/Common.h"
#include "Luau/Config.h"
#include "Luau/FileUtils.h"
#include "Luau/LuauConfig.h"

#include <array>
#include <string>
#include <string_view>

// Luwu: `.luwu` files are Luwu code, which isn't guaranteed to run in upstream Luau, and `.luwon` files are data
// (Luwu object notation). Two candidates for one module are ambiguous whatever their extensions, so `a.luwu` next to
// `a.luau` or `a.luwon` is an error.
const std::array<std::string_view, 4> kSuffixes = {".luwu", ".luau", ".lua", ".luwon"};
const std::array<std::string_view, 4> kInitSuffixes = {"/init.luwu", "/init.luau", "/init.lua", "/init.luwon"};

struct ResolvedRealPath
{
    NavigationStatus status;
    std::string realPath;
};

bool VfsFiles::isFile(const std::string& path) const
{
    return ::isFile(path);
}

bool VfsFiles::isDirectory(const std::string& path) const
{
    return ::isDirectory(path);
}

std::optional<std::string> VfsFiles::readFile(const std::string& path) const
{
    return ::readFile(path);
}

bool VfsFiles::reachesRoot() const
{
    return false;
}

bool VfsFiles::withinTop(const std::string& directory) const
{
    if (!top)
        return true;

    std::string normalized = normalizePath(directory);
    if (normalized == *top)
        return true;
    std::string prefix = !top->empty() && top->back() == '/' ? *top : *top + "/";
    return normalized.compare(0, prefix.size(), prefix) == 0;
}

const VfsFiles& VfsFiles::disk()
{
    static const VfsFiles files;
    return files;
}

VfsNavigator::VfsNavigator(const VfsFiles& files)
    : files(&files)
{
}

static ResolvedRealPath getRealPath(const VfsFiles& files, std::string modulePath)
{
    bool found = false;
    std::string suffix;

    size_t lastSlash = modulePath.find_last_of('/');
    LUAU_ASSERT(lastSlash != std::string::npos);
    std::string lastComponent = modulePath.substr(lastSlash + 1);

    if (lastComponent != "init")
    {
        for (std::string_view potentialSuffix : kSuffixes)
        {
            if (files.isFile(modulePath + std::string(potentialSuffix)))
            {
                if (found)
                    return {NavigationStatus::Ambiguous};

                suffix = potentialSuffix;
                found = true;
            }
        }
    }
    if (files.isDirectory(modulePath))
    {
        if (found)
            return {NavigationStatus::Ambiguous};

        for (std::string_view potentialSuffix : kInitSuffixes)
        {
            if (files.isFile(modulePath + std::string(potentialSuffix)))
            {
                if (found)
                    return {NavigationStatus::Ambiguous};

                suffix = potentialSuffix;
                found = true;
            }
        }

        found = true;
    }

    if (!found)
        return {NavigationStatus::NotFound};

    return {NavigationStatus::Success, modulePath + suffix};
}

static bool hasSuffix(std::string_view str, std::string_view suffix)
{
    return str.size() >= suffix.size() && str.substr(str.size() - suffix.size()) == suffix;
}

static std::string getModulePath(std::string filePath)
{
    for (char& c : filePath)
    {
        if (c == '\\')
            c = '/';
    }

    std::string_view pathView = filePath;

    if (isAbsolutePath(pathView))
    {
        size_t firstSlash = pathView.find_first_of('/');
        LUAU_ASSERT(firstSlash != std::string::npos);
        pathView.remove_prefix(firstSlash);
    }

    for (std::string_view suffix : kInitSuffixes)
    {
        if (hasSuffix(pathView, suffix))
        {
            pathView.remove_suffix(suffix.size());
            // Luwu: an `init` file at the root stands for the root, `/`. Upstream gives an empty module path, which
            // getRealPath asserts on. Only a root `init` file reaches this upstream, but types.register can name one.
            if (pathView.empty())
                return "/";
            return std::string(pathView);
        }
    }
    for (std::string_view suffix : kSuffixes)
    {
        if (hasSuffix(pathView, suffix))
        {
            pathView.remove_suffix(suffix.size());
            return std::string(pathView);
        }
    }

    return std::string(pathView);
}

NavigationStatus VfsNavigator::updateRealPaths()
{
    ResolvedRealPath result = getRealPath(*files, modulePath);
    ResolvedRealPath absoluteResult = getRealPath(*files, absoluteModulePath);
    if (result.status != NavigationStatus::Success || absoluteResult.status != NavigationStatus::Success)
        return result.status;

    realPath = isAbsolutePath(result.realPath) ? absolutePathPrefix + result.realPath : result.realPath;
    absoluteRealPath = absolutePathPrefix + absoluteResult.realPath;
    return NavigationStatus::Success;
}

NavigationStatus VfsNavigator::resetToStdIn()
{
    std::optional<std::string> cwd = getCurrentWorkingDirectory();
    if (!cwd)
        return NavigationStatus::NotFound;

    realPath = "./stdin";
    absoluteRealPath = normalizePath(*cwd + "/stdin");
    modulePath = "./stdin";
    absoluteModulePath = getModulePath(absoluteRealPath);

    size_t firstSlash = absoluteRealPath.find_first_of('/');
    LUAU_ASSERT(firstSlash != std::string::npos);
    absolutePathPrefix = absoluteRealPath.substr(0, firstSlash);

    return NavigationStatus::Success;
}

NavigationStatus VfsNavigator::resetToPath(const std::string& path)
{
    std::string normalizedPath = normalizePath(path);

    if (isAbsolutePath(normalizedPath))
    {
        modulePath = getModulePath(normalizedPath);
        absoluteModulePath = modulePath;

        size_t firstSlash = normalizedPath.find_first_of('/');
        LUAU_ASSERT(firstSlash != std::string::npos);
        absolutePathPrefix = normalizedPath.substr(0, firstSlash);
    }
    else
    {
        std::optional<std::string> cwd = getCurrentWorkingDirectory();
        if (!cwd)
            return NavigationStatus::NotFound;

        modulePath = getModulePath(normalizedPath);
        std::string joinedPath = normalizePath(*cwd + "/" + normalizedPath);
        absoluteModulePath = getModulePath(joinedPath);

        size_t firstSlash = joinedPath.find_first_of('/');
        LUAU_ASSERT(firstSlash != std::string::npos);
        absolutePathPrefix = joinedPath.substr(0, firstSlash);
    }

    return updateRealPaths();
}

// Luwu: how far up navigation goes is up to `files`: the root only when it allows that, and never above its `top`.
// Upstream always stops one level below the root.
NavigationStatus VfsNavigator::toParent()
{
    if (absoluteModulePath == "/")
        return NavigationStatus::NotFound;

    size_t numSlashes = 0;
    for (char c : absoluteModulePath)
    {
        if (c == '/')
            numSlashes++;
    }
    LUAU_ASSERT(numSlashes > 0);

    if (numSlashes == 1 && !files->reachesRoot())
        return NavigationStatus::NotFound;

    std::string parent = normalizePath(absoluteModulePath + "/..");
    if (!files->withinTop(absolutePathPrefix + parent))
        return NavigationStatus::NotFound;

    modulePath = normalizePath(modulePath + "/..");
    absoluteModulePath = parent;

    // There is no ambiguity when navigating up in a tree.
    NavigationStatus status = updateRealPaths();
    return status == NavigationStatus::Ambiguous ? NavigationStatus::Success : status;
}

NavigationStatus VfsNavigator::toChild(const std::string& name)
{
    if (name == ".config")
        return NavigationStatus::NotFound;

    modulePath = normalizePath(modulePath + "/" + name);
    absoluteModulePath = normalizePath(absoluteModulePath + "/" + name);

    return updateRealPaths();
}

std::string VfsNavigator::getFilePath() const
{
    return realPath;
}

std::string VfsNavigator::getAbsoluteFilePath() const
{
    return absoluteRealPath;
}

std::string VfsNavigator::getConfigPath(const std::string& filename) const
{
    std::string_view directory = realPath;

    for (std::string_view suffix : kInitSuffixes)
    {
        if (hasSuffix(directory, suffix))
        {
            directory.remove_suffix(suffix.size());
            return std::string(directory) + '/' + filename;
        }
    }
    for (std::string_view suffix : kSuffixes)
    {
        if (hasSuffix(directory, suffix))
        {
            directory.remove_suffix(suffix.size());
            return std::string(directory) + '/' + filename;
        }
    }

    return std::string(directory) + '/' + filename;
}

VfsNavigator::ConfigStatus VfsNavigator::getConfigStatus() const
{
    bool luaurcExists = files->isFile(getConfigPath(Luau::kConfigName));
    bool luauConfigExists = files->isFile(getConfigPath(Luau::kLuauConfigName));

    if (luaurcExists && luauConfigExists)
        return ConfigStatus::Ambiguous;
    else if (luauConfigExists)
        return ConfigStatus::PresentLuau;
    else if (luaurcExists)
        return ConfigStatus::PresentJson;
    else
        return ConfigStatus::Absent;
}

std::optional<std::string> VfsNavigator::getConfig() const
{
    ConfigStatus status = getConfigStatus();
    LUAU_ASSERT(status == ConfigStatus::PresentJson || status == ConfigStatus::PresentLuau);

    if (status == ConfigStatus::PresentJson)
        return files->readFile(getConfigPath(Luau::kConfigName));
    else if (status == ConfigStatus::PresentLuau)
        return files->readFile(getConfigPath(Luau::kLuauConfigName));

    LUAU_UNREACHABLE();
}
