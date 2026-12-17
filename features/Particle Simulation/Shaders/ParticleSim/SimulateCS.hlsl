#include "Common/FrameBuffer.hlsli"
#include "Common/SharedData.hlsli"
#include "ParticleSim/Common.hlsli"

RWStructuredBuffer<ParticleSim::Particle> Particles : register(u0);

#if defined(SKYLIGHTING)
#	include "Skylighting/Skylighting.hlsli"

Texture2D<float> ZenithDepth : register(t1);

bool ZenithOccluderDepth(float3 positionMS, out float occluderDepth)
{
	float gap;
	uint2 dims;
	const bool captured = Skylighting::SampleZenith(ZenithDepth, positionMS, gap, dims);
	occluderDepth = Skylighting::ZenithProject(positionMS).z - gap;
	return captured;
}

bool SolidRoofAt(float3 position, out float roofZ, out float2 roofSlope)
{
	roofZ = 0.0;
	roofSlope = 0.0;
	const float reach = 12.0;
	float3 relative = position - FrameBuffer::CameraPosAdjust.xyz;
	float centre, east, west, north, south;
	if (!ZenithOccluderDepth(relative, centre) || !ZenithOccluderDepth(relative + float3(reach, 0.0, 0.0), east) ||
		!ZenithOccluderDepth(relative - float3(reach, 0.0, 0.0), west) || !ZenithOccluderDepth(relative + float3(0.0, reach, 0.0), north) ||
		!ZenithOccluderDepth(relative - float3(0.0, reach, 0.0), south))
		return false;
	float depth = Skylighting::ZenithProject(relative).z;
	float depthPerUnit = (Skylighting::ZenithProject(relative + float3(0.0, 0.0, 64.0)).z - depth) / 64.0;
	if (abs(depthPerUnit) < 1e-7)
		return false;
	float height = (centre - depth) / depthPerUnit;
	float2 across = float2(east - west, north - south) / depthPerUnit;
	float bumpiness = (abs(east + west - 2.0 * centre) + abs(north + south - 2.0 * centre)) / abs(depthPerUnit);
	roofSlope = across / (2.0 * reach);
	if (bumpiness > 10.0 || dot(roofSlope, roofSlope) > 4.0)
		return false;
	roofZ = position.z + height;
	return true;
}
#endif

static const uint kRestingFlag = ParticleSim::FlagResting;

void Unrest(inout ParticleSim::Particle particle)
{
	particle.Extra.w += particle.Age - particle.Velocity.z;
	particle.Type &= ~(ParticleSim::FlagResting | ParticleSim::FlagFloating);
	particle.Lifetime = min(max(particle.Lifetime, particle.Age + ParticleSim::LeafFlightTime + ParticleSim::LeafGroundTime), ParticleSim::LeafMaxAge());
}

void SimulateGnat(inout ParticleSim::Particle particle, uint index, float3 force)
{
	float deltaTime = ParticleSim::DeltaTime;
	uint salt = asuint(ParticleSim::Time);
	float3 jitter = float3(ParticleSim::Hash(index, salt + 11u), ParticleSim::Hash(index, salt + 12u), ParticleSim::Hash(index, salt + 13u)) * 2.0 - 1.0;
	float3 toCentre = particle.Extra.xyz - particle.Position;
	float3 target = toCentre * 3.0 + jitter * 45.0;
	particle.Velocity = lerp(particle.Velocity, target, 1.0 - exp(-4.0 * deltaTime)) + jitter * 260.0 * deltaTime + force;
	float speed = length(particle.Velocity);
	if (speed > 70.0)
		particle.Velocity *= 70.0 / speed;
	particle.Position += particle.Velocity * deltaTime;
	particle.Extra.xyz += force * 0.05;
}

void SimulateBird(inout ParticleSim::Particle particle, uint index)
{
	float deltaTime = ParticleSim::DeltaTime;
	float phase = ParticleSim::Hash(index, asuint(particle.GroundZ)) * 6.28318530718;
	if (particle.Extra.w > 0.0) {
		float2 offset = particle.Position.xy - particle.Extra.xy;
		float angle = atan2(offset.y, offset.x) + particle.Growth * deltaTime;
		float2 direction;
		sincos(angle, direction.y, direction.x);
		particle.Position = float3(particle.Extra.xy + direction * particle.Extra.w, particle.Extra.z + sin(particle.Age * 0.35 + phase) * 60.0);
		particle.Velocity = float3(float2(-direction.y, direction.x) * particle.Growth * particle.Extra.w, 0.0);
	} else {
		particle.Position += particle.Velocity * deltaTime;
		particle.Position.z += sin(particle.Age * 1.3 + phase) * 6.0 * deltaTime;
	}
}

void SimulateBat(inout ParticleSim::Particle particle, uint index)
{
	float deltaTime = ParticleSim::DeltaTime;
	if (deltaTime <= 0.0)
		return;
	float phase = ParticleSim::Hash(index, asuint(particle.GroundZ)) * 6.28318530718;
	float time = particle.Age;
	float2 offset = particle.Position.xy - particle.Extra.xy;
	float jitter = sin(time * 3.1 + phase) * 0.9 + sin(time * 7.3 + phase * 2.1) * 0.5;
	float angle = atan2(offset.y, offset.x) + (particle.Growth + jitter) * deltaTime;
	float radius = particle.Extra.w * (1.0 + 0.35 * sin(time * 1.3 + phase * 1.7) + 0.15 * sin(time * 4.7 + phase * 3.3));
	float2 direction;
	sincos(angle, direction.y, direction.x);
	float3 next = float3(particle.Extra.xy + direction * radius, particle.Extra.z + sin(time * 2.1 + phase) * 70.0 + sin(time * 5.9 + phase * 1.3) * 25.0);
	particle.Velocity = (next - particle.Position) / deltaTime;
	particle.Position = next;
}

void SimulateFish(inout ParticleSim::Particle particle)
{
	float deltaTime = ParticleSim::DeltaTime;
	particle.Velocity.z -= ParticleSim::Gravity * deltaTime;
	particle.Position += particle.Velocity * deltaTime;
	if (particle.Velocity.z < 0.0 && particle.Position.z < particle.Extra.z - 4.0)
		particle.Lifetime = 0.0;
}

void SimulateEmber(inout ParticleSim::Particle particle, uint index, float3 force)
{
	float deltaTime = ParticleSim::DeltaTime;
	uint salt = asuint(particle.GroundZ);
	float phase = ParticleSim::Hash(index, salt) * 6.28318530718;
	float time = particle.Age;
	float buoyancy = particle.Extra.x;
	float heat = exp(-time * particle.Extra.y);
	float2 eddy = float2(sin(time * 4.3 + phase * 1.9), cos(time * 3.7 + phase * 2.7)) + 0.5 * float2(sin(time * 9.7 + phase * 3.3), cos(time * 8.9 + phase * 4.1));
	float lift = 120.0 * buoyancy * exp(-time * 0.5) - 30.0 * (1.0 - heat);
	float3 air = float3(ParticleSim::Wind * ParticleSim::LeafWind * 0.8 + eddy * 32.0 * buoyancy, lift);
	particle.Velocity = lerp(particle.Velocity, air, 1.0 - exp(-lerp(0.7, 1.8, saturate(buoyancy)) * deltaTime)) + force;
	particle.Velocity.z -= ParticleSim::Gravity * 0.3 * saturate(1.0 - buoyancy) * deltaTime;
	uint tick = (uint)(time * 10.0);
	if (buoyancy > 0.0 && ParticleSim::Hash(index, salt + tick * 7u) > 0.97) {
		float3 kick = float3(ParticleSim::Hash(index, salt + tick * 7u + 1u), ParticleSim::Hash(index, salt + tick * 7u + 2u), ParticleSim::Hash(index, salt + tick * 7u + 3u)) * 2.0 - 1.0;
		particle.Velocity += kick * 500.0 * deltaTime;
	}
	particle.Position += particle.Velocity * deltaTime;
	if (particle.Velocity.z < 0.0 && particle.Position.z < particle.GroundZ - 60.0)
		particle.Lifetime = 0.0;
}

void SimulateButterfly(inout ParticleSim::Particle particle, uint index, float3 force)
{
	float deltaTime = ParticleSim::DeltaTime;
	float seed = ParticleSim::Hash(index, asuint(particle.GroundZ));
	float phase = seed * 6.28318530718;
	float time = particle.Age;
	float heading = phase + time * 0.25 + (sin(time * 0.7 + phase * 1.7) + 0.6 * sin(time * 1.9 + phase * 4.1)) * 1.4;
	float speed = 28.0 + 14.0 * sin(time * 0.9 + phase * 2.3);
	bool water;
	float ground = ParticleSim::LeafSurfaceZ(particle, water);
	float hoverZ = ground + particle.Growth + sin(time * 0.6 + phase) * 10.0;
	float beat = sin(time * ParticleSim::ButterflyWingBeat + seed * 114.0);
	float climb = clamp((hoverZ - particle.Position.z) * 1.2, -30.0, 30.0);
	float3 target = float3(float2(cos(heading), sin(heading)) * speed + ParticleSim::Wind * ParticleSim::LeafWind * 0.3, climb);
	particle.Velocity = lerp(particle.Velocity, target, 1.0 - exp(-3.0 * deltaTime)) + force;
	particle.Position += particle.Velocity * deltaTime;
	particle.Position.z = max(particle.Position.z + beat * 20.0 * deltaTime, ground + 3.0);
}

void SimulateMoth(inout ParticleSim::Particle particle, uint index, float3 force)
{
	float deltaTime = ParticleSim::DeltaTime;
	float seed = ParticleSim::Hash(index, asuint(particle.GroundZ));
	float phase = seed * 6.28318530718;
	float time = particle.Age;
	uint salt = asuint(ParticleSim::Time);
	float3 jitter = float3(ParticleSim::Hash(index, salt + 21u), ParticleSim::Hash(index, salt + 22u), ParticleSim::Hash(index, salt + 23u)) * 2.0 - 1.0;
	float3 toCentre = particle.Extra.xyz - particle.Position;
	float distance = max(length(toCentre), 1e-3);
	float3 inward = toCentre / distance;
	float2 around = float2(-inward.y, inward.x);
	float aroundLength = length(around);
	around = aroundLength > 1e-3 ? around / aroundLength : float2(1.0, 0.0);
	float orbit = particle.Extra.w * (0.7 + 0.5 * sin(time * 0.9 + phase * 3.0));
	float3 target = float3(around * particle.Growth * lerp(35.0, 60.0, frac(seed * 7.1)), sin(time * 2.3 + phase * 5.0) * 18.0) + inward * (distance - orbit) * 2.5 + jitter * 30.0;
	particle.Velocity = lerp(particle.Velocity, target, 1.0 - exp(-5.0 * deltaTime)) + jitter * 180.0 * deltaTime + force;
	float speed = length(particle.Velocity);
	if (speed > 90.0)
		particle.Velocity *= 90.0 / speed;
	particle.Position += particle.Velocity * deltaTime;
	if (distance < 6.0)
		particle.Position -= inward * (6.0 - distance);
}

void SimulateDragonfly(inout ParticleSim::Particle particle, uint index, float3 force)
{
	float deltaTime = ParticleSim::DeltaTime;
	float seed = ParticleSim::Hash(index, asuint(particle.GroundZ));
	float period = lerp(1.2, 2.4, frac(seed * 5.3));
	uint leg = (uint)(particle.Age / period + seed * 10.0) * 0x9E3779B9u + index;
	float3 offset = float3(ParticleSim::Hash(leg, 1u) * 2.0 - 1.0, ParticleSim::Hash(leg, 2u) * 2.0 - 1.0, (ParticleSim::Hash(leg, 3u) * 2.0 - 1.0) * 0.12) * particle.Extra.w;
	float3 target = (particle.Extra.xyz + offset - particle.Position) * 4.0;
	float speed = length(target);
	if (speed > 260.0)
		target *= 260.0 / speed;
	particle.Velocity = lerp(particle.Velocity, target, 1.0 - exp(-6.0 * deltaTime)) + force;
	particle.Position += particle.Velocity * deltaTime;
	if (dot(particle.Velocity.xy, particle.Velocity.xy) > 225.0)
		particle.Growth = atan2(particle.Velocity.y, particle.Velocity.x);
}

void SimulatePollen(inout ParticleSim::Particle particle, uint index, float3 force)
{
	float deltaTime = ParticleSim::DeltaTime;
	float phase = ParticleSim::Hash(index, asuint(particle.GroundZ)) * 6.28318530718;
	float time = particle.Age;
	// Motes hang in still indoor air: a slow Brownian drift, no wind.
	bool mote = (particle.Type & ParticleSim::FlagMote) != 0;
	float drift = mote ? 0.25 : 1.0;
	float2 wander = float2(sin(time * 0.31 + phase * 1.7), cos(time * 0.27 + phase * 2.3)) * 5.0 * drift;
	bool water;
	float ground = ParticleSim::LeafSurfaceZ(particle, water);
	float hoverZ = ground + particle.Growth + sin(time * 0.5 + phase) * 4.0 * drift;
	float climb = clamp((hoverZ - particle.Position.z) * 0.4, -8.0, 8.0) * drift;
	float3 target = float3(wander + ParticleSim::Wind * ParticleSim::LeafWind * 0.5 * (mote ? 0.0 : 1.0), climb);
	particle.Velocity = lerp(particle.Velocity, target, 1.0 - exp(-0.8 * deltaTime)) + force;
	particle.Position += particle.Velocity * deltaTime;
	particle.Position.z = max(particle.Position.z, ground + 2.0);
}

void SimulateFirefly(inout ParticleSim::Particle particle, uint index)
{
	float deltaTime = ParticleSim::DeltaTime;
	float seed = ParticleSim::Hash(index, asuint(particle.GroundZ));
	float phase = seed * 6.28318530718;
	float time = particle.Age;
	uint kind;
	float flash = ParticleSim::FireflyFlash(seed, ParticleSim::Hash(asuint(particle.GroundZ)), ParticleSim::Time, kind);

	float pace = 0.45 + 0.55 * saturate(sin(time * 0.31 + phase * 2.9) * 1.5 + 0.5);
	float2 wander = float2(sin(time * 0.53 + phase * 1.7) + 0.5 * sin(time * 1.31 + phase * 4.1),
						cos(time * 0.47 + phase * 2.3) + 0.5 * sin(time * 1.13 + phase * 5.3)) *
	                22.0 * pace;
	float planarSpeed = length(particle.Velocity.xy);
	float2 heading = planarSpeed > 1e-3 ? particle.Velocity.xy / planarSpeed : float2(1.0, 0.0);
	wander += heading * flash * (kind == 0u ? 18.0 : 8.0);
	bool water;
	float ground = ParticleSim::LeafSurfaceZ(particle, water);
	float hoverZ = ground + particle.Growth + sin(time * 0.8 + phase) * 8.0;
	float climb = clamp((hoverZ - particle.Position.z) * 0.8, -25.0, 25.0) + sin(time * 1.7 + phase * 3.0) * 6.0 + flash * (kind == 0u ? 26.0 : 6.0);
	float3 target = float3(wander + ParticleSim::Wind * ParticleSim::LeafWind * 0.15, climb);

	particle.Velocity = lerp(particle.Velocity, target, 1.0 - exp(-lerp(1.5, 4.0, flash) * deltaTime));
	particle.Position += particle.Velocity * deltaTime;
	particle.Position.z = max(particle.Position.z, ground + 2.0);
}

void SimulateLeaf(inout ParticleSim::Particle particle, uint index, float3 force)
{
	if (particle.Type & ParticleSim::FlagBat) {
		SimulateBat(particle, index);
		return;
	}
	if (particle.Type & ParticleSim::FlagBird) {
		SimulateBird(particle, index);
		return;
	}
	if (particle.Type & ParticleSim::FlagFish) {
		SimulateFish(particle);
		return;
	}
	if (particle.Age >= ParticleSim::LeafMaxAge()) {
		particle.Lifetime = 0.0;
		return;
	}
	if (particle.Type & ParticleSim::FlagGnat) {
		SimulateGnat(particle, index, force);
		return;
	}
	if (particle.Type & ParticleSim::FlagPollen) {
		SimulatePollen(particle, index, force);
		return;
	}
	if (particle.Type & ParticleSim::FlagMoth) {
		SimulateMoth(particle, index, force);
		return;
	}
	if (particle.Type & ParticleSim::FlagWinged) {
		SimulateButterfly(particle, index, force);
		return;
	}
	if (particle.Type & ParticleSim::FlagDragonfly) {
		SimulateDragonfly(particle, index, force);
		return;
	}
	if (particle.Type & ParticleSim::FlagEmber) {
		SimulateEmber(particle, index, force);
		return;
	}
	if (particle.Type & ParticleSim::FlagFirefly) {
		particle.Velocity += force;
		SimulateFirefly(particle, index);
		return;
	}

	float deltaTime = ParticleSim::DeltaTime;
	float seed = ParticleSim::Hash(index, asuint(particle.GroundZ));
	bool needle = (particle.Type & ParticleSim::FlagNeedle) != 0;
	bool chaff = (particle.Type & ParticleSim::FlagChaff) != 0;
	bool fluff = (particle.Type & ParticleSim::FlagFluff) != 0;
	bool resting = (particle.Type & ParticleSim::FlagResting) != 0;
	uint frameSalt = asuint(ParticleSim::Time);

	float forceStrength = length(force) / max(deltaTime, 1e-4);
	bool perched = (particle.Type & ParticleSim::FlagPerched) != 0;
	if (resting && !perched && forceStrength > 150.0) {
		Unrest(particle);
		particle.Velocity = force / max(deltaTime, 1e-4) * 0.08 + float3(0.0, 0.0, 40.0);
		resting = false;
	} else if (!resting) {
		particle.Velocity += force;
	}

	float2 wind = ParticleSim::Wind * ParticleSim::LeafWind;
	float windStrength = ParticleSim::LeafWind > 0.0 ? saturate(length(ParticleSim::Wind) / 60.0) : 0.0;

	if (ParticleSim::LeafFlags & ParticleSim::LeafFlagReact) {
		[loop] for (uint m = 0; m < ParticleSim::MoverCount; m++)
		{
			float4 moverPosition = ParticleSim::Movers[m * 2];
			float4 moverVelocity = ParticleSim::Movers[m * 2 + 1];
			float moverSpeed = length(moverVelocity.xy);
			if (moverSpeed < 25.0 || (resting && (fluff || perched)))
				continue;
			float dz = particle.Position.z - moverPosition.z;
			if (dz < -24.0 || dz > moverVelocity.w)
				continue;

			float2 moveDirection = moverVelocity.xy / moverSpeed;
			float2 offset = particle.Position.xy - moverPosition.xy;
			float along = dot(offset, moveDirection);
			float2 side = float2(-moveDirection.y, moveDirection.x);
			float across = dot(offset, side);
			float distance = length(float2(along < 0.0 ? along * 0.45 : along, across));
			if (distance >= moverPosition.w)
				continue;

			float weight = 1.0 - distance / moverPosition.w;
			float speedFactor = saturate((moverSpeed - 25.0) / 300.0);
			if (resting) {
				float chance = weight * (0.35 + speedFactor) * deltaTime * 14.0;
				if (ParticleSim::Hash(index * 31u + m, frameSalt) < chance) {
					float r0 = ParticleSim::Hash(index, frameSalt + 1u);
					float r1 = ParticleSim::Hash(index, frameSalt + 2u);
					float r2 = ParticleSim::Hash(index, frameSalt + 3u);
					float offsetLength = length(offset);
					float2 outward = offsetLength > 1e-3 ? offset / offsetLength : moveDirection;
					float lift = lerp(50.0, 150.0, r2) * (0.4 + speedFactor) * (needle ? 0.6 : 1.0);
					Unrest(particle);
					particle.Velocity = float3(moverVelocity.xy * lerp(0.35, 0.9, r0) + outward * lerp(15.0, 50.0, r1) * (0.5 + speedFactor), lift);
					resting = false;
				}
			} else {
				float pull = saturate(weight * deltaTime * 3.0);
				particle.Velocity.xy += (moverVelocity.xy * 0.8 - particle.Velocity.xy) * pull;
				particle.Velocity.xy += side * sign(across) * weight * speedFactor * 90.0 * deltaTime;
				particle.Velocity.z += weight * speedFactor * 120.0 * deltaTime;
			}
		}
	}

	bool water;
	float surfaceZ = ParticleSim::LeafSurfaceZ(particle, water);

	if (resting) {
		bool floating = (particle.Type & ParticleSim::FlagFloating) != 0;
		float liftThreshold = 0.4;
		if (!floating && !fluff && !perched && windStrength > liftThreshold) {
			float2 windDirection = wind / max(length(wind), 1e-3);
			float gust = sin(ParticleSim::Time * 0.7 + dot(particle.Position.xy, windDirection) * 0.004 + seed * 2.0) * 0.5 + 0.5;
			float chance = (windStrength - liftThreshold) * 0.15 * gust * gust * 2.0 * deltaTime * (needle ? 0.5 : 1.0);
			if (ParticleSim::Hash(index, frameSalt + 7u) < chance) {
				float r0 = ParticleSim::Hash(index, frameSalt + 8u);
				float r1 = ParticleSim::Hash(index, frameSalt + 9u);
				Unrest(particle);
				particle.Velocity = float3(wind * lerp(0.6, 1.2, r0), lerp(40.0, 100.0, r1) * windStrength);
				resting = false;
			}
		}

		if (resting) {
			if (floating) {
				particle.Velocity.xy = lerp(particle.Velocity.xy, wind * 0.12, 1.0 - exp(-0.8 * deltaTime));
				particle.Position.xy += particle.Velocity.xy * deltaTime;
				particle.Position.z = ParticleSim::LeafSurfaceZ(particle, water);
			} else {
				particle.Velocity.xy = 0.0;
				particle.Position.z = surfaceZ;
			}
			return;
		}
	}

	float yaw = ParticleSim::LeafYaw(particle, ParticleSim::Hash(index, asuint(particle.GroundZ) ^ 0x5bd1e995u));
	float2 slipDirection = float2(-sin(yaw), cos(yaw));
	float lateral = cos(ParticleSim::LeafOrientationAge(particle) * abs(particle.Growth) + seed * 6.28318530718) * (needle ? 12.0 : (fluff ? 4.0 : 40.0));
	float terminal = needle ? 95.0 : (fluff ? 9.0 : 58.0);
	float drag = needle ? 2.0 : (fluff ? 1.6 : 3.2);
	float time = ParticleSim::Time;
	float phase = seed * 6.28318530718;
	float3 eddy = float3(sin(time * 1.3 + phase * 1.7), sin(time * 1.7 + phase * 2.3), 0.4 * sin(time * 2.3 + phase * 3.1)) * (chaff ? 18.0 : 10.0);
	float2 windDirection = length(wind) > 1e-3 ? wind / length(wind) : float2(1.0, 0.0);
	float2 across = float2(-windDirection.y, windDirection.x) * windStrength * (chaff ? 50.0 : 30.0) * sin(time * 1.3 + phase * 2.9);
	float updraft = windStrength * ((chaff ? 90.0 : 45.0) * (0.6 * sin(time * 2.1 + phase * 3.7) + 0.4 * sin(time * 0.9 + phase * 1.3)) + (chaff ? 30.0 : 10.0)) + (chaff ? 8.0 * sin(time * 1.1 + phase * 2.3) + 6.0 : 0.0);
	float3 target = float3(wind * (chaff ? 1.0 : 0.9) + slipDirection * lateral + across, updraft - terminal) + eddy;
	particle.Velocity = lerp(particle.Velocity, target, 1.0 - exp(-drag * deltaTime));
	float previousZ = particle.Position.z;
	particle.Position += particle.Velocity * deltaTime;

	surfaceZ = ParticleSim::LeafSurfaceZ(particle, water);
#if defined(SKYLIGHTING)
	float roofZ;
	float2 roofSlope;
	if (particle.Velocity.z <= 0.0 && SolidRoofAt(particle.Position, roofZ, roofSlope) && roofZ > surfaceZ + 24.0 && previousZ >= roofZ - 6.0 && particle.Position.z <= roofZ + ParticleSim::LeafLift) {
		particle.Position.z = roofZ + ParticleSim::LeafLift;
		particle.Velocity = float3(0.0, 0.0, particle.Age);
		particle.Extra.xyz = float3(roofSlope, roofZ);
		particle.Type |= ParticleSim::FlagResting | ParticleSim::FlagPerched;
		particle.Lifetime = min(particle.Lifetime, particle.Age + ParticleSim::LeafGroundTime * lerp(0.75, 1.25, frac(seed * 13.7)) * (chaff ? 0.3 : 1.0));
		return;
	}
#endif
	if (particle.Position.z <= surfaceZ && particle.Velocity.z <= 0.0) {
		particle.Position.z = surfaceZ;
		particle.Velocity = float3(0.0, 0.0, particle.Age);
		particle.Type |= ParticleSim::FlagResting | (water ? ParticleSim::FlagFloating : 0u);
		float stay = ParticleSim::LeafGroundTime * lerp(0.75, 1.25, frac(seed * 13.7)) * (chaff ? 0.3 : 1.0);
		particle.Lifetime = min(particle.Lifetime, particle.Age + stay * (water ? 0.6 : 1.0));
	}
}

[numthreads(64, 1, 1)] void main(uint3 dispatchID : SV_DispatchThreadID) {
	uint index = dispatchID.x;
	if (index >= ParticleSim::LeafBase + ParticleSim::LeafMax)
		return;

	ParticleSim::Particle particle = Particles[index];
	if (particle.Lifetime <= 0.0)
		return;

	float deltaTime = ParticleSim::DeltaTime;
	particle.Age += deltaTime;
	if (particle.Age >= particle.Lifetime || any(isnan(particle.Position))) {
		particle.Lifetime = 0.0;
		Particles[index] = particle;
		return;
	}

	uint type = particle.Type & 0xFFu;
	float3 force = ParticleSim::ForceParams.x > 0.5 ? ParticleSim::ForceAcceleration(particle.Position) * deltaTime : 0.0;

	if (type == ParticleSim::TypeLeaf) {
		SimulateLeaf(particle, index, force);
	} else if (type == ParticleSim::TypeClod || type == ParticleSim::TypeDroplet) {
		if (!(particle.Type & kRestingFlag)) {
			particle.Velocity += force * (type == ParticleSim::TypeClod ? 0.25 : 0.4);
			particle.Velocity.z -= ParticleSim::Gravity * deltaTime;
			particle.Velocity *= exp(-0.4 * deltaTime);
			particle.Position += particle.Velocity * deltaTime;

			if (particle.Position.z <= particle.GroundZ) {
				if (type == ParticleSim::TypeDroplet) {
					particle.Lifetime = 0.0;
				} else {
					particle.Position.z = particle.GroundZ + particle.Size * 0.3;
					particle.Velocity = 0.0;
					particle.Type |= kRestingFlag;
					particle.Lifetime = min(particle.Lifetime, particle.Age + 0.6 * ParticleSim::LifetimeScale);
				}
			}
		}
	} else if (type == ParticleSim::TypeSnow && (particle.Type & ParticleSim::FlagDrift)) {
		float phase = particle.Extra.w * 6.28318530718;
		float windSpeed = length(ParticleSim::Wind);
		float2 windDirection = windSpeed > 1e-3 ? ParticleSim::Wind / windSpeed : normalize(particle.Velocity.xy + float2(1e-4, 0.0));
		float windStrength = saturate(windSpeed / 60.0);
		float time = ParticleSim::Time;
		float gust = 0.75 + 0.18 * sin(time * 1.9 + phase) + 0.07 * sin(time * 4.3 + phase * 2.0);
		float2 across = float2(-windDirection.y, windDirection.x) * 22.0 * sin(time * 2.7 + phase * 3.0);
		float2 target = windDirection * (100.0 + 260.0 * windStrength) * gust + across;
		particle.Velocity += force * 0.8;
		particle.Velocity.xy = lerp(particle.Velocity.xy, target, 1.0 - exp(-1.5 * deltaTime));
		float surface = particle.GroundZ + dot(particle.Extra.xy, particle.Position.xy);
#if defined(SKYLIGHTING)
		float roofZ;
		float2 roofSlope;
		if (SolidRoofAt(particle.Position, roofZ, roofSlope) && roofZ > surface)
			surface = roofZ;
#endif
		float hover = particle.Extra.z * (0.8 + 0.4 * sin(time * 1.3 + phase * 4.0));
		particle.Velocity.z = lerp(particle.Velocity.z, (surface + hover - particle.Position.z) * 2.0, 1.0 - exp(-2.0 * deltaTime));
		particle.Position += particle.Velocity * deltaTime;
		particle.Position.z = max(particle.Position.z, surface + 0.5);
	} else {
		float drag = type == ParticleSim::TypeSnow ? 2.4 : (type == ParticleSim::TypeMist ? 3.5 : (type == ParticleSim::TypeBreath ? 2.2 : 2.8));
		float lift = type == ParticleSim::TypeSnow ? -45.0 : (type == ParticleSim::TypeMist ? -20.0 : (type == ParticleSim::TypeBreath ? 4.0 : 6.0));
		float damping = 1.0 - exp(-drag * deltaTime);

		particle.Velocity += force * 0.8;
		particle.Velocity.xy = lerp(particle.Velocity.xy, ParticleSim::Wind, damping);
		particle.Velocity.z = lerp(particle.Velocity.z, 0.0, damping) + lift * deltaTime;
		particle.Position += particle.Velocity * deltaTime;

		float floorHeight = particle.GroundZ + particle.Size * 0.35;
		if (particle.Position.z < floorHeight) {
			particle.Position.z = floorHeight;
			particle.Velocity.z = max(particle.Velocity.z, 0.0);
		}
	}

	Particles[index] = particle;
}
