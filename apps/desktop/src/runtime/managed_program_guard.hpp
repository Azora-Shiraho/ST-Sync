#pragma once
#include <QString>
#include <memory>
namespace stsync::desktop {
// Windows custody of verified program files and the surrounding namespace.
class ManagedProgramGuard final {
public:
    static std::shared_ptr<ManagedProgramGuard> create(const QString& root, QString* error);
    ~ManagedProgramGuard();
    bool protect_file(const QString& relative, QString* error);
    bool current() const;
private:
    ManagedProgramGuard();
    struct Impl;
    std::unique_ptr<Impl> m;
};
}
