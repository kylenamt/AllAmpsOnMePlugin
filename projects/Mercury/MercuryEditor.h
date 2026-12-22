#pragma once

#include <array>
#include <memory>

#include <ParameterComponents.h>

#include "gui/MercuryLookAndFeel.h"
#include "gui/AmpSlotComponent.h"
#include "gui/LcdReadout.h"
#include "gui/MorphPad.h"
#include "gui/ProfileLibrary.h"

namespace mercury
{

class MercuryProcessor;

// "Morph field" editor: dark cyan/graphite panel, a color-mosaic morph pad
// with an adjustable extrapolation RANGE, 4 corner cards, a knob row (EQ or
// core knobs, see updateToneView()), and a CAB IR strip. Ported from the design handoff in
// .claude/design_handoff_morph_pad.
class MercuryEditor : public juce::AudioProcessorEditor, private juce::Timer
{
public:
    explicit MercuryEditor(MercuryProcessor& processor);
    ~MercuryEditor() override;

    void paint(juce::Graphics&) override;
    void resized() override;

private:
    // Label that fires onClick on mouseDown -- used for the CAB IR name,
    // which (unlike a button) has no border/background of its own, just
    // centered plain text sitting in the CAB IR bar's own recessed panel.
    class ClickableLabel : public juce::Label
    {
    public:
        std::function<void()> onClick;
        void mouseDown(const juce::MouseEvent&) override;
    };

    void timerCallback() override;
    void refreshCorners();
    void handleSelect(int corner);
    void handlePaste(int corner);
    void handleClear(int corner);
    void handlePick(int corner, int profileIndex);
    void doPaste(int corner, const juce::String& json, bool allowRunMismatch);

    // Model selector (the status pill in the header).
    void showModelMenu();
    void browseForModel();
    void loadModel(const juce::File& file);
    void refreshModelChip();

    // Cabinet IR (the name text in the CAB IR bar).
    void showCabMenu();
    void browseForIr();
    void loadIr(const juce::File& file);
    void refreshCabChip();
    void updateCabText(); // text/colour only; called from refreshCabChip() and on cabOn changes

    MercuryProcessor& proc_;

    MercuryLookAndFeel lookAndFeel_;
    juce::TooltipWindow tooltipWindow_{this};

    MorphPad pad_;
    std::array<std::unique_ptr<AmpSlotComponent>, 4> slots_;
    ProfileLibrary library_;

    LcdReadout presetChip_;
    juce::Label help_;

    // RANGE / SMOOTH controls block, below the corner cards. SLERP is a third
    // row in the same block, visible only for a model whose embeddings are
    // normalised (MorphModel::embeddingsNormalized()) -- see refreshModelChip().
    mrta::ParameterSlider rangeSlider_;
    mrta::ParameterSlider smoothSlider_;
    juce::Label rangeLabel_, rangeValue_;
    juce::Label smoothLabel_, smoothValue_;
    mrta::ParameterButton slerpToggle_;
    juce::Label slerpLabel_;

    // Knob row: Input, four tone knobs | EQ/CORE switch | Output. The switch
    // (pid::toneCore) picks which tone stage is applied, and the four tone
    // slots show that stage: the EQ (Bass, Mid, Treble, Presence: filters after
    // the model) or the core knobs (Drive, Bass, Mid, Treble: move the model's
    // embedding, so the amp itself changes). The switch only exists for a model
    // that ships core knobs; any other model always uses the EQ.
    mrta::ParameterSlider inputGain_;
    mrta::ParameterSlider eqBass_;
    mrta::ParameterSlider eqMid_;
    mrta::ParameterSlider eqTreble_;
    mrta::ParameterSlider eqPresence_;
    mrta::ParameterSlider outputGain_;
    std::array<juce::Label, 6> knobLabels_;
    std::array<juce::Label, 6> knobValues_;

    // Core knobs (Drive, Bass, Mid, Treble). Each parameter stores an offset;
    // the knob shows a *position*: where the current blend sits on that knob
    // (Knobs::progress) plus the offset, clamped to the knob's range and drawn
    // on a 0..10 dial. So with nothing turned a high-gain blend shows Drive
    // high and a clean one shows it low, and the dial follows the pad. Turning
    // the knob sets offset = position - progress; double-click returns to 0.
    // Plain sliders rather than ParameterSliders, since the dial value is not
    // the parameter value -- see updateCoreKnobs().
    static constexpr int kNumCoreKnobs = 4;
    std::array<juce::Slider, kNumCoreKnobs> coreKnobs_;
    std::array<juce::RangedAudioParameter*, kNumCoreKnobs> coreParams_{};
    std::array<double, kNumCoreKnobs> coreProgress_{}; // the blend's own position per knob
    std::array<juce::Label, kNumCoreKnobs> coreLabels_;
    std::array<juce::Label, kNumCoreKnobs> coreValues_;
    bool updatingCoreKnobs_ = false; // set while the dials are moved from code
    // Sets all four offsets back to 0, i.e. back to the blend's own sound. Sits
    // under the EQ/CORE switch, shown with the core knobs, enabled when any is turned.
    juce::TextButton coreReset_;
    void resetCoreKnobs();
    void updateCoreKnobs();          // recompute the positions; moves the dials not being dragged
    double coreMinProgress_ = 0.2, coreMaxProgress_ = 0.8;

    mrta::ParameterButton toneSwitch_;
    juce::Label toneEqLabel_, toneCoreLabel_;
    void updateToneView(); // shows the EQ or core knobs and the switch, per model + switch state
    bool lastToneCore_ = false;

    // CAB IR bar: engraved label, clickable IR name (opens the load menu),
    // on/off switch.
    juce::Label cabLabel_;
    ClickableLabel cabName_;
    mrta::ParameterButton cabToggle_;
    bool lastCabOn_ = true;

    // Bounds cached in resized(), drawn in paint().
    juce::Rectangle<float> dividerBounds_;
    juce::Rectangle<float> wordmarkBounds_;
    juce::Rectangle<float> helpBounds_;
    juce::Rectangle<float> controlsBlockBounds_;
    juce::Rectangle<float> knobRowBounds_;
    float knobDividerX_ = 0.0f;                    // no switch: one divider, Output side
    float toneSwitchLeftX_ = 0.0f, toneSwitchRightX_ = 0.0f; // switch shown: dividers either side
    juce::Rectangle<float> cabBarBounds_;
    float cabDividerX_ = 0.0f;

    int lastCornerGen_ = -1;
    int lastModelGen_ = -1;
    int lastIrGen_ = -1;

    // Kept alive for the duration of the async native file dialog.
    std::unique_ptr<juce::FileChooser> chooser_;

    JUCE_DECLARE_NON_COPYABLE_WITH_LEAK_DETECTOR(MercuryEditor)
};

} // namespace mercury
