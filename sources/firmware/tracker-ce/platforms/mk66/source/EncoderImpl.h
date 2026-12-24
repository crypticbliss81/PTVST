#ifndef SOURCE_ENCODERIMPL_H_
#define SOURCE_ENCODERIMPL_H_
#include "Encoder.h"
#include "Platform.h"

class EncoderImpl : Encoder
{
  public:
    virtual void setAcceleration(int acceleration) override;
    virtual void setResolution(int resolution) override;
    virtual void setRawTap(void (*tap)(int counts)) override { rawTap = tap; }

    void init();
    void update();

  private:
    uint32_t encTimer;
    void (*rawTap)(int counts) = nullptr;
    cEncoder encoderDriver;
};

#endif /* SOURCE_ENCODERIMPL_H_ */
