#include "Entities.h"

#include "WorldScript.h"

#include <Windows.h>

#include <cstring>

#include <Glacier/Hash.h>

namespace Entities {
const STemplateEntityBlueprint* TemplateOf(ZEntityBlueprintFactoryBase* p_Blueprint) {
    return p_Blueprint && p_Blueprint->IsTemplateEntityBlueprintFactory()
        ? static_cast<ZTemplateEntityBlueprintFactory*>(p_Blueprint)->m_pTemplateEntityBlueprint : nullptr;
}

std::string_view MemberName(const STemplateBlueprintSubEntity& p_Member) {
    return std::string_view(p_Member.entityName.c_str(), p_Member.entityName.size());
}

MemberKeys KeysFor(const SceneKeys::Conversations& p_Catalog, ZEntityBlueprintFactoryBase* p_Factory) {
    if (!p_Factory || !p_Factory->IsTemplateEntityBlueprintFactory())
        return {};
    return { TemplateOf(p_Factory), p_Catalog.Find(p_Factory->m_ridResource.GetID()) };
}

const uint8_t* PropertyAddress(const ZEntityRef& p_Ref, const char* p_Name, std::string_view* p_TypeName) {
    return PropertyAddress(p_Ref, Hash::Crc32(p_Name, std::strlen(p_Name)), p_TypeName);
}

const uint8_t* PropertyAddress(const ZEntityRef& p_Ref, uint32_t p_Id, std::string_view* p_TypeName) {
    const auto* s_Entity = p_Ref.GetEntity();
    const auto* s_Type = s_Entity ? s_Entity->GetType() : nullptr;

    if (!s_Type || !s_Type->m_pPropertyData)
        return nullptr;

    for (uint32_t i = 0; i < s_Type->m_pPropertyData->size(); ++i) {
        const SPropertyData& s_Property = (*s_Type->m_pPropertyData)[i];

        if (s_Property.m_nPropertyID != p_Id)
            continue;

        const auto* s_Info = s_Property.GetPropertyInfo();

        if (!s_Info || (s_Info->m_propertyInfo.m_Flags & EPropertyInfoFlags::E_HAS_GETTER_SETTER))
            return nullptr;

        if (p_TypeName) {
            const auto* s_TypeId = s_Info->m_propertyInfo.m_Type;
            const auto* s_TypeInfo = s_TypeId ? s_TypeId->GetTypeInfo() : nullptr;
            *p_TypeName = s_TypeInfo && s_TypeInfo->pszTypeName ? s_TypeInfo->pszTypeName : "";
        }
        return reinterpret_cast<const uint8_t*>(p_Ref.m_pObj) + s_Property.m_nPropertyOffset;
    }

    return nullptr;
}

bool ProbeBytes(const void* p_At, uint8_t* p_Out, size_t p_Size) noexcept {
    __try {
        std::memcpy(p_Out, p_At, p_Size);
        return true;
    }
    __except (EXCEPTION_EXECUTE_HANDLER) {
        return false;
    }
}

bool PokeBytes(void* p_At, const uint8_t* p_In, size_t p_Size) noexcept {
    __try {
        std::memcpy(p_At, p_In, p_Size);
        return true;
    }
    __except (EXCEPTION_EXECUTE_HANDLER) {
        return false;
    }
}

bool ProbeTypeName(const STypeID* p_Type, char* p_Out, size_t p_Size) noexcept {
    __try {
        const auto* s_Info = p_Type ? p_Type->GetTypeInfo() : nullptr;
        const char* s_Name = s_Info ? s_Info->pszTypeName : nullptr;
        size_t i = 0;
        for (; s_Name && i + 1 < p_Size && s_Name[i]; ++i)
            p_Out[i] = s_Name[i];
        p_Out[i] = 0;
        return i > 0;
    }
    __except (EXCEPTION_EXECUTE_HANDLER) {
        p_Out[0] = 0;
        return false;
    }
}

std::string NativeTypeName(const ZEntityRef& p_Ref) {
    const auto* s_Type = p_Ref ? p_Ref->GetType() : nullptr;
    char s_Name[96];
    if (!s_Type || !s_Type->m_pInterfaceData || s_Type->m_pInterfaceData->size() == 0 ||
        !ProbeTypeName((*s_Type->m_pInterfaceData)[0].m_Type, s_Name, sizeof(s_Name)))
        return {};
    return s_Name;
}

bool HasMissionInput(const ZEntityRef& p_Ref, uint32_t p_Pin) {
    auto* s_Type = p_Ref ? p_Ref->GetType() : nullptr;
    if (!s_Type || !s_Type->m_pInputPins)
        return false;

    // The live pin table stores the ID at +0x20 in each 0x28-byte entry.
    static_assert(sizeof(SPinData) == 0x28);
    for (const auto& s_Entry : *s_Type->m_pInputPins) {
        uint32_t s_Id = 0;
        std::memcpy(&s_Id, reinterpret_cast<const uint8_t*>(&s_Entry) + 0x20, sizeof(s_Id));
        if (s_Id == p_Pin)
            return true;
    }
    return false;
}

PinSignal TrySignalMissionPin(const ZEntityRef& p_Ref, uint32_t p_Pin, const ZObjectRef& p_Data, bool p_Input) noexcept {
    __try {
        if (p_Input) {
            // The engine invokes void handlers. Its dispatch return register is not a success result.
            if (!HasMissionInput(p_Ref, p_Pin))
                return PinSignal::NoInput;
            if (WorldScript::BlocksReplay(p_Ref.m_pObj, p_Pin))
                return PinSignal::Blocked;
            p_Ref.SignalInputPin(p_Pin, p_Data);
        }
        else {
            p_Ref.SignalOutputPin(p_Pin, p_Data);
        }
        return PinSignal::Ran;
    }
    __except (EXCEPTION_EXECUTE_HANDLER) {
        return PinSignal::Threw;
    }
}

bool SignalMissionPin(const ZEntityRef& p_Ref, uint32_t p_Pin, const ZObjectRef& p_Data, bool p_Input) noexcept {
    return TrySignalMissionPin(p_Ref, p_Pin, p_Data, p_Input) == PinSignal::Ran;
}
}
