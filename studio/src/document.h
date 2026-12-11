// The patch being edited: its JSON (the one truth: the graph view and the inspector read and edit
// it), its file, undo / redo, and the file's comments.
#pragma once

#include <filesystem>
#include <string>
#include <vector>

#include "json.h"

using sc::json::Value;

// building and editing JSON values
Value jnum(double x);
Value jstr(const std::string& s);
Value jbool(bool b);
Value jarr();
Value jobj();
Value* jget(Value& obj, const std::string& key);
void jset(Value& obj, const std::string& key, Value v);   // replaces, or appends in place
void jerase(Value& obj, const std::string& key);

class Document {
public:
    std::string path;          // empty: not saved yet
    Value root;
    bool dirty = false;
    int inlineComments = 0;    // // comments inside the body: saving drops them (the header block is kept)

    bool load(const std::string& path, std::string* err);
    bool loadText(const std::string& text, std::string* err);   // a new, unsaved patch
    bool save(std::string* err);                                // to path
    std::string text() const;                                   // as it would be saved
    std::string dir() const;                                    // where its samples are
    std::string name() const;                                   // for the title bar

    // undo: call before each change (a drag calls it once, when it starts)
    void checkpoint();
    bool undo();
    bool redo();

    Value& nodes();            // the "nodes" list (made if missing)
    Value& controls();
    Value* node(const std::string& id);
    Value* control(const std::string& id);
    bool idTaken(const std::string& id) const;         // by a node, control or knob, or a source
    std::string freshId(const std::string& stem) const;

    bool changedOnDisk();      // the file was changed by something else since it was loaded / saved

private:
    std::string header_;       // the // comment block before the opening brace
    std::vector<std::string> undo_, redo_;
    std::filesystem::file_time_type mtime_{};
    void stamp();
};
