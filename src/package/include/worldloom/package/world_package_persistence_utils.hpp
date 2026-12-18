#pragma once

#include <worldloom/core/file_persistence.hpp>

// 保留包模块原有入口；所有调用共享基础层的系统句柄和唯一锁注册表。
namespace worldloom::package {
using worldloom::core::SyncFileDescriptor;
using worldloom::core::SyncDirectory;
using worldloom::core::AcquireExclusiveLock;
using worldloom::core::ReleaseExclusiveLock;
using worldloom::core::ScopedExclusiveLock;
namespace lock_detail = worldloom::core::lock_detail;
} // namespace worldloom::package
