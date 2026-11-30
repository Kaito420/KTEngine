//=====================================================================================
// SerializerRegistry.cpp
// Author:Kaito Aoki
// Date:2026/02/12
//=====================================================================================

#include "SerializerRegistry.h"
#include "ComponentRegistry.h"

void RegisterAllComponents() {
	//二重登録防止
	static bool initialized = false;
	if (initialized) return;
	initialized = true;

	//Componentの列挙
	ComponentRegistry::Register<RigidBody>("RigidBody");
	ComponentRegistry::Register<ColliderBox>("ColliderBox");
	ComponentRegistry::Register<ColliderSphere>("ColliderSphere");
	ComponentRegistry::Register<ColliderCapsule>("ColliderCapsule");
	ComponentRegistry::Register<ColliderMesh>("ColliderMesh");
	ComponentRegistry::Register<Cube>("Cube");
	ComponentRegistry::Register<Sphere>("Sphere");
	ComponentRegistry::Register<Capsule>("Capsule");
	ComponentRegistry::Register<Shader>("Shader");
	ComponentRegistry::Register<Square>("Square");
	ComponentRegistry::Register<SkyDome>("SkyDome");
	ComponentRegistry::Register<ModelRenderer>("ModelRenderer");
	ComponentRegistry::Register<Animator>("Animator");
	ComponentRegistry::Register<Particle>("Particle");
	ComponentRegistry::Register<Billboard>("Billboard");
	ComponentRegistry::Register<BillboardEffect>("BillboardEffect");
	ComponentRegistry::Register<Fade>("Fade");
	ComponentRegistry::Register<Wave>("Wave");
	ComponentRegistry::Register<FractalGenerator>("FractalGenerator");
	ComponentRegistry::Register<ProceduralMesh>("ProceduralMesh");
	ComponentRegistry::Register<WaterField>("WaterField");
}