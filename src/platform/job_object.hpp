#pragma once

namespace vrctt::platform {

// Windows Job Object with JOB_OBJECT_LIMIT_KILL_ON_JOB_CLOSE so child processes never orphan.
class JobObject {
public:
    JobObject() = default;
    ~JobObject();
    JobObject(const JobObject&)            = delete;
    JobObject& operator=(const JobObject&) = delete;

    bool create();
    bool assign_process(void* process_handle);
    void close();

private:
    void* handle_{nullptr};
};

} // namespace vrctt::platform
