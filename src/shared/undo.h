#pragma once

// Keep the host's undo block balanced even when an edit throws.
class UndoBlock {
  public:
    explicit UndoBlock(const char *description, int flags = -1)
        : m_description(description), m_flags(flags) {
        if (m_description) {
            Undo_BeginBlock2(NULL);
        }
    }
    ~UndoBlock() {
        if (m_description) {
            Undo_EndBlock2(NULL, m_description, m_flags);
            UpdateArrange();
        }
    }
    UndoBlock(const UndoBlock &) = delete;
    UndoBlock &operator=(const UndoBlock &) = delete;

  private:
    const char *m_description;
    int m_flags;
};
