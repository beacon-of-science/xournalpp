#include "XournalScheduler.h"

#include <array>   // for array
#include <deque>   // for _Deque_iterator, deque, operator!=
#include <mutex>   // for lock_guard
#include <string>  // for string

#include "control/jobs/Scheduler.h"  // for JOB_PRIORITY_URGENT, JOB_PRIORIT...

#include "PreviewJob.h"  // for PreviewJob
#include "RenderJob.h"   // for RenderJob

class SidebarPreviewBaseEntry;
class XojPageView;

XournalScheduler::XournalScheduler() { this->name = "XournalScheduler"; }

XournalScheduler::~XournalScheduler() = default;

void XournalScheduler::removeSidebar(SidebarPreviewBaseEntry* preview) {
    // Wait for running jobs to finish: Currently running jobs may still be
    //  using `preview`, and, as such, it is not completely removed.
    bool waitForTaskCompletion = true;
    removeSource(preview, JOB_TYPE_PREVIEW, JOB_PRIORITY_HIGH, waitForTaskCompletion);
}

void XournalScheduler::removePage(XojPageView* view) {
    removeSource(view, JOB_TYPE_RENDER, JOB_PRIORITY_URGENT, false);
    removeSource(view, JOB_TYPE_RENDER, JOB_PRIORITY_LOW, true);
}

void XournalScheduler::removeAllJobs() {
    std::lock_guard lock{this->jobQueueMutex};

    for (size_t priority = JOB_PRIORITY_URGENT; priority < JOB_N_PRIORITIES; priority++) {
        std::deque<Job*>& queue = *this->jobQueue[priority];
        auto it = queue.begin();

        while (it != queue.end()) {
            Job* job = *it;

            // Only remove PREVIEW and RENDER jobs; we aren't
            // responsible for other types of jobs.
            JobType type = job->getType();
            if (type == JOB_TYPE_PREVIEW || type == JOB_TYPE_RENDER) {
                job->deleteJob();

                it = queue.erase(it);

                job->unref();
                job = nullptr;
            } else {
                ++it;
            }
        }
    }
}

void XournalScheduler::finishTask() { std::lock_guard lock{this->jobRunningMutex}; }

void XournalScheduler::removeSource(void* source, JobType type, JobPriority priority, bool awaitFinishTask) {
    {
        std::lock_guard lock{this->jobQueueMutex};
        std::deque<Job*>& queue = *this->jobQueue[priority];

        auto it = queue.begin();

        while (it != queue.end()) {
            Job* job = *it;

            if (job->getType() == type && job->getSource() == source) {
                it = queue.erase(it);

                job->deleteJob();
                job->unref();
                job = nullptr;
            } else {
                ++it;
            }
        }
    }

    // wait until the last job is done
    // we can be sure we don't access "source"
    if (awaitFinishTask) {
        finishTask();
    }
}

auto XournalScheduler::existsSource(void* source, JobType type, JobPriority priority) -> bool {
    bool exists = false;
    std::lock_guard lock{this->jobQueueMutex};

    for (Job* job: *this->jobQueue[priority]) {
        if (job->getType() == type && job->getSource() == source) {
            exists = true;
            break;
        }
    }

    return exists;
}

void XournalScheduler::addRepaintSidebar(SidebarPreviewBaseEntry* preview) {
    if (existsSource(preview, JOB_TYPE_PREVIEW, JOB_PRIORITY_HIGH)) {
        return;
    }

    auto* job = new PreviewJob(preview);
    addJob(job, JOB_PRIORITY_HIGH);
    job->unref();
}

void XournalScheduler::addRerenderPage(XojPageView* view, JobPriority priority) {
    {
        std::lock_guard lock{this->jobQueueMutex};
        // Already queued at target or higher priority?
        for (size_t p = JOB_PRIORITY_URGENT; p <= static_cast<size_t>(priority); ++p) {
            for (Job* job: *this->jobQueue[p]) {
                if (job->getType() == JOB_TYPE_RENDER && job->getSource() == view) {
                    return;
                }
            }
        }
        // Promote from lower priority queue if an urgent render is now requested
        for (size_t p = static_cast<size_t>(priority) + 1; p < JOB_N_PRIORITIES; ++p) {
            auto& q = *this->jobQueue[p];
            for (auto it = q.begin(); it != q.end(); ++it) {
                Job* job = *it;
                if (job->getType() == JOB_TYPE_RENDER && job->getSource() == view) {
                    q.erase(it);
                    this->jobQueue[priority]->push_back(job);
                    this->jobQueueCond.notify_all();
                    return;
                }
            }
        }
    }

    auto* job = new RenderJob(view);
    addJob(job, priority);
    job->unref();
}

void XournalScheduler::pruneStalePageRenders(const std::unordered_set<XojPageView*>& keepViews) {
    std::lock_guard lock{this->jobQueueMutex};
    for (size_t priority = JOB_PRIORITY_URGENT; priority < JOB_N_PRIORITIES; ++priority) {
        std::deque<Job*>& queue = *this->jobQueue[priority];
        auto it = queue.begin();
        while (it != queue.end()) {
            Job* job = *it;
            if (job->getType() == JOB_TYPE_RENDER &&
                keepViews.find(static_cast<XojPageView*>(job->getSource())) == keepViews.end()) {
                it = queue.erase(it);
                job->deleteJob();
                job->unref();
            } else {
                ++it;
            }
        }
    }
}
