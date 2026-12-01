// Runtime vtables for subclassing Apple's IOAcceleratorFamily2 classes without their headers.
// A subclass is declared against a minimal stand-in of the family class (right instance size, exported
// constructor/destructor/metaclass). Its constructor then swaps the object's vtable for a copy of the family
// class's real vtable (every `__ZTV...` is exported) with our destructor/getMetaClass and our own slots
// patched in. Inherited slots therefore run Apple's exact code; we only write the vendor hooks.
#pragma once
#include <libkern/c++/OSObject.h>
#include <IOKit/IOLib.h>

struct AnaVT {
	const void *const *family;	// the family vtable symbol (offset-to-top and typeinfo first)
	unsigned nslots;
	bool built;
	void *table[2 + 400];
};

static inline void anaInstallVT(OSObject *obj, AnaVT &vt, const int *slots, void *const *fns, int n)
{
	void **compiled = *(void ***)obj;	// ours, set by the compiler before the body runs
	if (!vt.built) {
		for (unsigned i = 0; i < 2 + vt.nslots; i++)
			vt.table[i] = (void *)vt.family[i];
		vt.table[2 + 0] = compiled[0];	// destructors
		vt.table[2 + 1] = compiled[1];
		vt.table[2 + 7] = compiled[7];	// getMetaClass
		for (int i = 0; i < n; i++)
			vt.table[2 + slots[i]] = fns[i];
		vt.built = true;
	}
	*(void ***)obj = &vt.table[2];
}

// a class whose constructor installs its runtime vtable (declare with OSDeclareDefaultStructors and installVT())
#define ANA_DEFINE_CLASS(className, superclassName)                                              \
	OSDefineMetaClassWithInit(className, superclassName, )                                   \
	OSMetaClassConstructorInit(className, superclassName, )                                  \
	OSObject *className ::MetaClass::alloc() const { return new className; }                 \
	className ::className() : superclassName(&gMetaClass) { gMetaClass.instanceConstructed(); installVT(); } \
	OSDefineOperatorMethods(className)

// declare a family class we only subclass: right size, Apple's constructor/destructor/metaclass
#define ANA_FAMILY_CLASS(className, sdkParent, size)                                             \
	class className : public sdkParent {                                                     \
		OSDeclareAbstractStructors(className)                                            \
	private:                                                                                 \
		uint8_t anaFamilyPrivate[(size) - sizeof(sdkParent)];                             \
	};

// a logging stub: up to 5 integer/pointer arguments, logs its first few calls, returns a fixed value
#define ANA_STUB(fn, label, retval)                                                              \
	static uintptr_t fn(void *self, uintptr_t a, uintptr_t b, uintptr_t c, uintptr_t d, uintptr_t e) \
	{                                                                                        \
		static int calls;                                                                \
		if (calls++ < 4)                                                                 \
			IOLog("anathema-ga: %s(%lx, %lx, %lx) -> %lx\n", label, a, b, c, (uintptr_t)(retval)); \
		return (uintptr_t)(retval);                                                      \
	}
