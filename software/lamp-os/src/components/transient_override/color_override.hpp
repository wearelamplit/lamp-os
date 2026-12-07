#pragma once

// ColorOverride: the operator-editing lock for one colour surface (base or
// shade). Set while the app's colour editor or a zone preview holds the
// surface, so wisp paint and expressions stand off it and the edit reads
// clean. Bounded by the editor's lifecycle, no timer.

namespace lamp {

class ColorOverride {
 public:
  void setOperatorEditing(bool editing) { operatorEditing_ = editing; }
  bool operatorEditing() const { return operatorEditing_; }

 private:
  bool operatorEditing_ = false;
};

}  // namespace lamp
