#ifndef SOURCE_BUTTONSBASEIMPL_H_
#define SOURCE_BUTTONSBASEIMPL_H_

#include "Keys.h"
#include "Platform.h"

class ButtonsBaseImpl : public SwitchGroup
{
  public:
    virtual void setHoldTime(int timeMs) override;
    virtual bool isButtonPressed(int buttonIdx) override;
    virtual void setActionCallback(ActionType action, void (*callback)(uint8_t)) override;
    virtual void setRawTap(void (*tap)(uint8_t index, bool pressed)) override;
    void disableInterrupts();
    bool update();

  protected:
    Keys buttonsDriver;
};

#endif /* SOURCE_BUTTONSBASEIMPL_H_ */
