// Jobs: what is to be written or checked for a board, kept with it, and where the results go. A job is one thing to
// do (the Gerber files, a drawing, the rule check); an output runs some of the jobs, or all, and puts what they
// write into a folder or a ZIP file. Run by ctrleda::jobs.
#pragma once

#include <map>
#include <string>
#include <vector>

namespace ctrleda::core {

struct Job {
    std::string id;     // told apart by it; outputs name jobs by it
    std::string kind;   // one of jobKinds(), or the name another program gave a job that is not known here
    std::string name;   // for people; empty = what the kind means
    std::map<std::string, std::string> options;   // only those that are not as usual
    bool operator==(const Job&) const = default;
};

struct JobOutput {
    std::string id;
    std::string name;
    bool archive = false;            // one ZIP file, not a folder
    std::string path;                // beside the board file when it is not a full path; ${PROJECTNAME} and others are filled in
    std::vector<std::string> jobs;   // ids, in the order they run; empty = all of them
    bool operator==(const JobOutput&) const = default;
};

struct JobSet {
    std::vector<Job> jobs;
    std::vector<JobOutput> outputs;
    bool empty() const { return jobs.empty() && outputs.empty(); }
    bool operator==(const JobSet&) const = default;
};

struct JobOption {
    enum class Kind { Switch, Choice, Number, Text };
    const char* key;
    const char* meaning;
    Kind kind;
    const char* usual;                                        // "yes" or "no" of a switch
    std::vector<std::pair<const char*, const char*>> choices = {};   // value, meaning
};

struct JobKind {
    const char* kind;
    const char* meaning;
    bool painted;   // drawn by the window's own painter: the program with a window does it, the command line does not
    std::vector<JobOption> options;
};

const std::vector<JobKind>& jobKinds();
const JobKind* jobKind(const std::string& kind);   // null when it is not known
// What a job says about an option, or what is usual.
std::string jobOption(const Job& job, const std::string& key);
bool jobSwitch(const Job& job, const std::string& key);
// An id no job and no output of the set has.
std::string freshJobId(const JobSet& set);
// The jobs an output runs, in their order.
std::vector<const Job*> jobsOf(const JobSet& set, const JobOutput& output);
// Everything for a manufacturer: the checks, then the files in one ZIP and the drawings in a folder.
JobSet usualJobs();

}  // namespace ctrleda::core
