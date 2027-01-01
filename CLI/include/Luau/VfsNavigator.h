// This file is part of the Luwu programming language and is licensed under MIT License; see LICENSE.txt for details
#pragma once

#include <optional>
#include <string>

// Luwu: the files a VfsNavigator and luwu-analyze's resolvers read. Upstream's read the disk only; the Analysis C API
// (luaanalysis.h) reads the modules and configs an embedder registered, in front of the disk or instead of it.
struct VfsFiles
{
    virtual ~VfsFiles() = default;

    virtual bool isFile(const std::string& path) const;
    virtual bool isDirectory(const std::string& path) const;
    virtual std::optional<std::string> readFile(const std::string& path) const;

    // Whether navigation may climb to the root directory and read a config there. The disk stops one level below the
    // root, as upstream does: a config at the root of a real file system would apply to every module on it.
    virtual bool reachesRoot() const;

    // The highest directory navigation and config reading may reach, as an absolute path, or nullopt for none
    std::optional<std::string> top;

    // Whether the absolute path `directory` is at or under `top`
    bool withinTop(const std::string& directory) const;

    static const VfsFiles& disk();
};

enum class NavigationStatus
{
    Success,
    Ambiguous,
    NotFound
};

class VfsNavigator
{
public:
    explicit VfsNavigator(const VfsFiles& files = VfsFiles::disk());

    NavigationStatus resetToStdIn();
    NavigationStatus resetToPath(const std::string& path);

    NavigationStatus toParent();
    NavigationStatus toChild(const std::string& name);

    std::string getFilePath() const;
    std::string getAbsoluteFilePath() const;

    // The same choices as Require's NavigationContext::ConfigStatus. They're separate because this class only walks the file
    // system and doesn't depend on Require.
    enum class ConfigStatus
    {
        Absent,
        Ambiguous,
        PresentJson,
        PresentLuau
    };

    ConfigStatus getConfigStatus() const;
    std::optional<std::string> getConfig() const;

private:
    std::string getConfigPath(const std::string& filename) const;

    NavigationStatus updateRealPaths();

    std::string realPath;
    std::string absoluteRealPath;
    std::string absolutePathPrefix;

    std::string modulePath;
    std::string absoluteModulePath;

    const VfsFiles* files;
};
