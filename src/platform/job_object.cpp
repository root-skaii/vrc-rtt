#include "platform/job_object.hpp"

#include <windows.h>

namespace vrctt::platform {

JobObject::~JobObject()
{
    close();
}

bool JobObject::create()
{
    close();
    HANDLE job = ::CreateJobObjectW(nullptr, nullptr);
    if (job == nullptr) { return false; }

    JOBOBJECT_EXTENDED_LIMIT_INFORMATION info{};
    info.BasicLimitInformation.LimitFlags = JOB_OBJECT_LIMIT_KILL_ON_JOB_CLOSE;
    if (!::SetInformationJobObject(job, JobObjectExtendedLimitInformation, &info, sizeof(info))) {
        ::CloseHandle(job);
        return false;
    }
    handle_ = job;
    return true;
}

bool JobObject::assign_process(void* process_handle)
{
    if (handle_ == nullptr || process_handle == nullptr) { return false; }
    return ::AssignProcessToJobObject(static_cast<HANDLE>(handle_), static_cast<HANDLE>(process_handle)) != FALSE;
}

void JobObject::close()
{
    if (handle_ != nullptr) {
        ::CloseHandle(static_cast<HANDLE>(handle_));
        handle_ = nullptr;
    }
}

} // namespace vrctt::platform
