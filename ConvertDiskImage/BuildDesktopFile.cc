#include <ResourceFile.h>
#include <BinaryIO.h>

#include <boost/filesystem.hpp>
#include <boost/program_options.hpp>

#include <cerrno>
#include <cstring>
#include <fstream>
#include <iostream>
#include <sstream>
#include <stdexcept>
#include <string>
#include <vector>

namespace fs = boost::filesystem;
namespace po = boost::program_options;
using std::string;

/*
    The Finder doesn't look for icons in the files each time, but collects them
    in an invisible file named "Desktop" in the root folder of the volume. It has
    the type 'FNDR', the creator 'ERIK' and these resources:

    'STR ' 0        "Finder 1.0"
    'APPL' 0        The applications on the volume. For each one:
                        ostype      creator
                        longword    ID of the folder it is in, 2 for the root
                        string      file name, a Pascal string
                    padded to an even size.
    creator 0       For each bundle, a resource that has its creator as the type:
                        longword    unknown, 0 works
                        word        ID of the 'BNDL' in the Desktop file
    'BNDL', 'FREF', 'ICN#' etc.
                    Copied from the files, with new IDs.

    A 'BNDL' resource contains:
        ostype      creator
        word        ID of the resource that has the creator as its type, 0
        word        number of resource types - 1
        For each type:
            ostype  resource type, 'ICN#' or 'FREF'
            word    number of resources - 1
            For each resource:
                word    local ID, which is what a 'FREF' uses to select an icon
                word    resource ID
*/

static const int kPreload = 0x04;
static const int kPurgeable = 0x20;
static const int kRootFolderID = 2;

class DesktopFile
{
    ResourceFile file;
    std::ostringstream applications;
    // The IDs don't need to match the ones in the original files.
    int nextID = 128;
    bool hasBundles = false;

    void addApplication(const string& name, ResType creator);
    void addBundle(const string& path, const Resource& bundle, const Resources& resources);
    int copyResource(ResType type, int id, const Resources& resources);
public:
    DesktopFile();
    void add(const string& path);
    void write(const string& path);
};

DesktopFile::DesktopFile()
{
    file.type = "FNDR";
    file.creator = "ERIK";
    file.resources.addResource(Resource("STR ", 0, "\x0A" "Finder 1.0", "", kPreload));
}

// Collects the creator and name of each input file with the type 'APPL', for the
// 'APPL' resource. It tells the Finder which application a creator belongs to.
void DesktopFile::addApplication(const string& name, ResType creator)
{
    ostype(applications, creator);
    longword(applications, kRootFolderID);
    byte(applications, name.size());
    applications << name;
    if(name.size() % 2 == 0)
        byte(applications, 0);
}

// Returns the new ID.
int DesktopFile::copyResource(ResType type, int id, const Resources& resources)
{
    // A bundle only lists the 'ICN#', but the others with the same ID belong to
    // it, and need to have the same ID in the Desktop file, too.
    std::vector<ResType> types { type };
    if(type == ResType("ICN#"))
        types = { "ICN#", "icl4", "icl8", "ics#", "ics4", "ics8" };

    int newID = nextID++;
    for(ResType t : types)
    {
        auto p = resources.resources.find(ResRef(t, id));
        if(p != resources.resources.end())
            file.resources.addResource(
                Resource(t, newID, p->second.getData(), "", kPurgeable | kPreload));
    }
    return newID;
}

void DesktopFile::addBundle(const string& path, const Resource& bundle, const Resources& resources)
{
    std::istringstream in(bundle.getData());
    std::ostringstream out;

    ResType creator = ostype(in);
    if(file.resources.resources.count(ResRef(creator, 0)))
    {
        std::cerr << "WARNING: " << path << ": ignoring the 'BNDL' resource with ID "
            << bundle.getID() << ", because one for the creator " << creator
            << " was already added, and a Desktop file can only have one for each creator.\n";
        return;
    }
    ostype(out, creator);
    word(out, word(in));
    // The counts are stored as the index of the last element, or -1 if there are none.
    int lastType = (short) word(in);
    word(out, lastType);
    for(int i = 0; in && i <= lastType; i++)
    {
        ResType type = ostype(in);
        ostype(out, type);
        int lastResource = (short) word(in);
        word(out, lastResource);
        for(int j = 0; in && j <= lastResource; j++)
        {
            word(out, word(in));    // the local ID stays the same
            int id = (short) word(in);
            word(out, copyResource(type, id, resources));
        }
    }
    // Reading past the end of the data makes the stream fail.
    if(!in)
        throw std::runtime_error("the 'BNDL' resource with ID " + std::to_string(bundle.getID())
            + " is truncated: it ends after " + std::to_string(bundle.getData().size())
            + " bytes, before the end of its resource list");
    hasBundles = true;

    int bundleID = nextID++;
    file.resources.addResource(
        Resource("BNDL", bundleID, out.str(), "", kPurgeable | kPreload));

    std::ostringstream creatorResource;
    longword(creatorResource, 0);
    word(creatorResource, bundleID);
    file.resources.addResource(
        Resource(creator, 0, creatorResource.str(), "", kPurgeable | kPreload));
}

void DesktopFile::add(const string& path)
{
    // ResourceFile doesn't report why a file can't be opened, so try it first.
    if(!std::ifstream(path, std::ios::binary))
        throw std::runtime_error(string("couldn't open file: ") + std::strerror(errno));
    ResourceFile input;
    if(!input.read(path, ResourceFile::Format::macbin))
        throw std::runtime_error("not a valid MacBinary file");

    string name = fs::path(path).stem().string();
    if(input.type == ResType("APPL"))
        addApplication(name, input.creator);
    for(const auto& p : input.resources.resources)
        if(p.first.type() == ResType("BNDL"))
            addBundle(path, p.second, input.resources);
}

void DesktopFile::write(const string& path)
{
    if(!hasBundles)
        std::cerr << "WARNING: " << path << ": the Desktop file has no icons, "
            "because there are no input files with a 'BNDL' resource.\n";
    if(!applications.str().empty())
        file.resources.addResource(Resource("APPL", 0, applications.str(), "", kPreload));
    if(!file.write(path))
        throw std::runtime_error("couldn't write file");
}

static po::options_description desc("Options");

static void usage()
{
    std::cerr << "Usage: BuildDesktopFile --output output.bin [input.bin...]\n";
    std::cerr << "Makes a Finder Desktop file with the icons of all input files.\n";
    std::cerr << desc << std::endl;
}

int main(int argc, char* argv[])
{
    string output;
    std::vector<string> inputs;

    desc.add_options()
        ("help,h", "show this help message")
        ("output,o", po::value<string>(&output), "output file");
    po::options_description hidden, alldesc;
    hidden.add_options()
        ("input", po::value<std::vector<string>>(&inputs), "input file");
    alldesc.add(desc).add(hidden);

    try
    {
        po::variables_map options;
        po::store(po::command_line_parser(argc, argv)
                .options(alldesc)
                .positional(po::positional_options_description().add("input", -1))
                .run(), options);
        po::notify(options);

        if(options.count("help"))
        {
            usage();
            return 0;
        }
    }
    catch(const po::error& e)
    {
        std::cerr << "ERROR: " << e.what() << std::endl << std::endl;
        usage();
        return 1;
    }

    if(output.empty())
    {
        usage();
        return 1;
    }

    DesktopFile desktop;
    for(const auto& input : inputs)
    {
        try
        {
            desktop.add(input);
        }
        catch(const std::exception& e)
        {
            std::cerr << "ERROR while processing input file: " << input << ": " << e.what() << std::endl;
            return 1;
        }
    }

    try
    {
        desktop.write(output);
    }
    catch(const std::exception& e)
    {
        std::cerr << "ERROR while writing output file: " << output << ": " << e.what() << std::endl;
        return 1;
    }

    return 0;
}
