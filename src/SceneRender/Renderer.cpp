#include "Renderer.h"

#include "CandidateCache.h"
#include "HiZCuller.h"
#include "InstanceBatch.h"

Renderer* Renderer::s_Current = nullptr;

Renderer::Renderer()
    : m_Candidates(std::make_unique<CandidateCache>()),
      m_Rings(std::make_unique<InstanceRings>()),
      m_HiZ(std::make_unique<HiZResources>()),
      m_Previous(s_Current) {
    s_Current = this;
}

Renderer::~Renderer() {
    s_Current = m_Previous;
}
