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
