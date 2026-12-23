// Traffic mode, faster. The game's traffic cars spend most of their time
// asking the engine the same things over and over: GetComponent on the same
// waypoints, writing friction curves that did not change, three rays per
// frame that can only matter next to another car, turning the wheels of cars
// nobody sees. These are the same methods with that removed; what a car
// decides and the forces it applies are the game's own, line by line
// (CarController and InstantiateAICar of 4.17.6).
//
// Native.Detour makes the game's compiled method jump here; `this` arrives
// as the first argument. The replaced methods keep their private state in
// Car, which starts from a copy of the original's fields.
using System;
using System.Collections.Generic;
using System.Reflection;
using UnityEngine;
using Obj = UnityEngine.Object;

namespace ECD
{
    internal static class Traffic
    {
        const BindingFlags ANY = BindingFlags.Instance | BindingFlags.Static | BindingFlags.Public | BindingFlags.NonPublic;
        static bool installed;

        // Once, before the first traffic game
        public static void Install()
        {
            if (installed) return;
            installed = true;
            bool ok = Hook(typeof(CarController), "OnEnable", "CarEnable") &&
                      Hook(typeof(CarController), "Update", "CarUpdate") &&
                      Hook(typeof(CarController), "FixedUpdate", "CarFixed") &&
                      Hook(typeof(InstantiateAICar), "UpdateTrafficInstantiate", "Spawn");
            Native.Log("traffic methods replaced: " + ok);
        }

        static bool Hook(Type t, string name, string ours)
        {
            MethodInfo a = t.GetMethod(name, ANY), b = typeof(Traffic).GetMethod(ours, ANY);
            return a != null && b != null && Native.Detour(a.MethodHandle.Value, b.MethodHandle.Value) == 0;
        }

        // A level was loaded. Its own cars may already have run, so only what
        // belonged to the previous one goes.
        public static void Reset()
        {
            for (int i = cars.Count - 1; i >= 0; i--) if (cars[i].c == null) cars.RemoveAt(i);
            tagged = null;
            if (points != null && (points.Length == 0 || points[0].go == null)) { points = null; spawner = null; }
        }

        class Wheel
        {
            public Transform t; public WheelCollider col; public Renderer r;
            public Vector3 startPos; public float curY, rotation, maxSteer, radius; public bool motor;
            public float brake, torque, steer, stiff, rpmNow;       // what the collider holds now
            public WheelFrictionCurve fwd, side;
        }

        class Car
        {
            public CarController c;
            public Transform t; public Rigidbody body;
            public GameObject playerGo; public Transform player;
            public Transform front, right, left;
            public AIContoller ai;
            public Wheel[] w;
            public AudioSource engine, skid; public float pitch;
            public float clearDistance, steerEvent, steer, rotateSpeed, shiftDelay, wantedRPM, curRotation, brackF, accel, frontScale, scale;
            public bool brake, wayActive, waysActive;
            public int waysRandom;
            public CarController.WayMove wayMove;
            public Vector3 centre; public bool centreSet, skidQuiet;
            public Transform cur, next; public Crossing curX, nextX; public TrafficWaypoint curW, nextW;

            public void Cur(Transform p) { cur = p; curX = p != null ? p.GetComponent<Crossing>() : null; curW = p != null ? p.GetComponent<TrafficWaypoint>() : null; }
            public void Next(Transform p) { next = p; nextX = p != null ? p.GetComponent<Crossing>() : null; nextW = p != null ? p.GetComponent<TrafficWaypoint>() : null; }
        }

        static readonly List<Car> cars = new List<Car>();

        static object F(object o, string name) { return o.GetType().GetField(name, ANY).GetValue(o); }

        static Car Get(CarController c)
        {
            for (int i = 0; i < cars.Count; i++) if ((object)cars[i].c == (object)c) return cars[i];
            Car s = new Car();
            s.c = c;
            s.t = c.transform; s.body = c.rigidbody;
            s.front = c.hitFront; s.right = c.hitRight; s.left = c.hitLeft;
            s.ai = (AIContoller)F(c, "ACScript");
            s.engine = (AudioSource)F(c, "audioSource");
            s.clearDistance = (float)F(c, "clearDistance");
            s.steerEvent = (float)F(c, "steerEvent");
            s.steer = (float)F(c, "steer");
            s.rotateSpeed = (float)F(c, "rotateSpeed");
            s.shiftDelay = (float)F(c, "shiftDelay");
            s.wantedRPM = (float)F(c, "wantedRPM");
            s.curRotation = (float)F(c, "curRotation");
            s.brackF = (float)F(c, "brackF");
            s.accel = (float)F(c, "accel");
            s.brake = (bool)F(c, "brake");
            s.wayActive = (bool)F(c, "wayActive");
            s.waysActive = (bool)F(c, "waysActive");
            s.waysRandom = (int)F(c, "waysRandom");
            s.wayMove = (CarController.WayMove)F(c, "wayMove");
            s.pitch = -1f;
            s.scale = s.t.lossyScale.x;
            s.frontScale = Mathf.Abs(s.front.lossyScale.x);
            GameObject skid = ((GameObject[])F(c, "Particle"))[0];
            if (skid != null) s.skid = skid.audio;
            SetPlayer(s, (GameObject)F(c, "player"));
            Array ws = (Array)F(c, "wheels");
            s.w = new Wheel[ws.Length];
            for (int i = 0; i < ws.Length; i++)
            {
                object o = ws.GetValue(i);
                Wheel w = s.w[i] = new Wheel();
                w.t = (Transform)F(o, "transform"); w.col = (WheelCollider)F(o, "col");
                w.startPos = (Vector3)F(o, "startPos"); w.curY = (float)F(o, "curY");
                w.rotation = (float)F(o, "rotation"); w.maxSteer = (float)F(o, "maxSteer"); w.motor = (bool)F(o, "motor");
                w.radius = w.col.radius;
                w.brake = w.col.brakeTorque; w.torque = w.col.motorTorque; w.steer = w.col.steerAngle;
                w.fwd = w.col.forwardFriction; w.side = w.col.sidewaysFriction;
                w.fwd.asymptoteValue = 5000f; w.fwd.extremumSlip = 2f; w.fwd.asymptoteSlip = 20f;
                w.stiff = -1f;
                w.r = w.t.GetComponentInChildren<Renderer>();
            }
            cars.Add(s);
            return s;
        }

        static void SetPlayer(Car s, GameObject go) { s.playerGo = go; s.player = go != null ? go.transform : null; }

        static void CarEnable(CarController c)
        {
            Car s = Get(c);
            SetPlayer(s, MySingleton<Manager>.Instance.gameLogic.instantiatedCar);
            s.ai.numCars++;
            s.clearDistance = s.ai.bigWaypointsDetectionArea;
            c.CancelInvoke("LookAtNextPoint");
            if (c.randomStart == 0)
            {
                s.wayMove = CarController.WayMove.Right;
                c.sideLength = UnityEngine.Random.Range(-0.5f, 0.5f);
            }
            else if (c.randomStart == 1)
            {
                s.wayMove = CarController.WayMove.Left;
                c.sideLength = UnityEngine.Random.Range(c.minSideLength, c.maxSideLength);
            }
            else if (c.randomStart == 2)
            {
                s.wayMove = CarController.WayMove.Right;
                c.sideLength = UnityEngine.Random.Range(c.minSideLength, c.maxSideLength);
            }
            if (c.carMode == CarMode.AICar) c.Invoke("LookAtNextPoint", 0.25f);
        }

        // ---- where the things tagged "Car" are: the rays below only react to
        // those, so with none close by they need not be cast
        static GameObject[] tagged; static Transform[] taggedT; static Vector3[] taggedAt;
        static float taggedUntil; static int taggedFrame;

        static bool CarNear(Car s, Vector3 at, float range)
        {
            float now = Time.time;
            if (tagged == null || now > taggedUntil || now < taggedUntil - 1f)
            {
                tagged = GameObject.FindGameObjectsWithTag("Car");
                taggedT = new Transform[tagged.Length]; taggedAt = new Vector3[tagged.Length];
                for (int i = 0; i < tagged.Length; i++) taggedT[i] = tagged[i].transform;
                taggedUntil = now + 0.5f; taggedFrame = -1;
            }
            if (taggedFrame != Time.frameCount)
            {
                taggedFrame = Time.frameCount;
                for (int i = 0; i < taggedT.Length; i++)
                    taggedAt[i] = taggedT[i] != null ? taggedT[i].position : new Vector3(0f, -100000f, 0f);
            }
            range *= range;
            for (int i = 0; i < taggedT.Length; i++)
                if ((object)taggedT[i] != (object)s.t && (taggedAt[i] - at).sqrMagnitude < range) return true;
            return false;
        }

        static void CarUpdate(CarController c)
        {
            Car s = Get(c);
            c.speed = s.body.velocity.magnitude * 3.6f;
            Vector3 pp = Vector3.zero;
            bool player = s.player != null;
            if (player)
            {
                pp = s.player.position;
                if ((s.t.position - pp).sqrMagnitude > s.clearDistance * s.clearDistance) s.ai.GetCarForInactiveTraffic(c.gameObject);
            }
            if (c.carMode == CarMode.Empty) s.brake = true;
            if (c.carMode == CarMode.Player || c.carMode == CarMode.Empty) return;

            float dt = Time.deltaTime;
            if (s.steerEvent != 0f) s.steerEvent = Mathf.SmoothStep(s.steerEvent, 0f, dt * 5f);

            Vector3 f = s.front.position;
            s.brake = false;
            if (player)
            {
                float d = (f - pp).sqrMagnitude;
                // the side points are on the same car, so only look when close
                if (d < 4f || d < 400f && Mathf.Abs(s.steer) > 0.1f &&
                    ((s.right.position - pp).sqrMagnitude < 2.25f || (s.left.position - pp).sqrMagnitude < 2.25f)) s.brake = true;
            }
            s.rotateSpeed = 1f;
            // the outer rays start 10 units to the side and are 6 long; a car
            // is less than 8 from its middle to its end
            if (CarNear(s, f, 10f * s.frontScale + 6.5f + 8f))
            {
                for (int i = 0; i != 3; i++)
                {
                    float x = i == 0 ? -1.5f : i == 1 ? 0f : 1.5f, len = i == 1 ? 3f : 6f;
                    RaycastHit hit;
                    if (!Physics.Raycast(s.front.TransformPoint((i - 1) * 10f, 0f, 0f), s.front.TransformDirection(x, 0f, len), out hit, len) ||
                        !hit.transform.CompareTag("Car")) continue;
                    if (i == 1) { s.brake = true; continue; }
                    s.rotateSpeed = 3f;
                    s.steerEvent = Mathf.SmoothStep(s.steerEvent, i == 0 ? 60f : -60f, dt * 8f);
                }
            }

            WayPoints(s, c, f);
            Transform next = c.next_point;
            if ((object)next != (object)s.next) s.Next(next);
            Vector3 v = s.t.InverseTransformPoint(next.position);
            c.sideLength = s.nextW != null && s.nextW.onlyOneWay ? 0f : 4f;
            float target = Mathf.Atan2(v.x + c.sideLength, v.z) * 57.29578f;
            target = Mathf.Clamp(target + s.steerEvent, -65f, 65f);
            s.steer = Mathf.SmoothStep(s.steer, target / 60f, c.steerSpeed / 3f);
        }

        static void WayPoints(Car s, CarController c, Vector3 front)
        {
            Transform next = c.next_point;
            if ((object)next != (object)s.next) s.Next(next);
            if (next != null && (object)next != (object)c.currentPoint)
            {
                float reach = s.nextX != null ? s.nextX.stopDistance : c.nextPointDistance;
                if ((front - next.position).sqrMagnitude < reach * reach) c.currentPoint = next;
            }
            Transform cur = c.currentPoint;
            if ((object)cur != (object)s.cur) s.Cur(cur);
            if (cur == null) return;
            if (s.curX != null)
            {
                if (!s.waysActive)
                {
                    c.next_point = RandomWay(s, c, next, s.curX);
                    s.waysActive = true;
                }
                return;
            }
            TrafficWaypoint w = s.curW;
            if (w.stop && (w.current == "next" && c.myStatue == "before" || w.current == "before" && c.myStatue == "next"))
            {
                s.brake = true;
                c.pointspeed = 0f;
            }
            else c.pointspeed = 10f;
            if (s.wayMove == CarController.WayMove.Right) { c.wayPoint2 = cur; c.next_point = w.way_next; }
            else if (s.wayMove == CarController.WayMove.Left) { c.wayPoint2 = cur; c.next_point = w.way_before; }
            s.waysActive = false;
        }

        static Transform Way(Crossing x, int i) { return i == 1 ? x.way1 : i == 2 ? x.way2 : i == 3 ? x.way3 : x.way4; }

        static Transform RandomWay(Car s, CarController c, Transform from, Crossing x)
        {
            if (!s.wayActive)
            {
                if (x.ways == 1) { s.waysRandom = 1; s.wayActive = true; }
                else
                {
                    Vector3 lhs = s.t.TransformDirection(Vector3.left), at = s.t.position;
                    for (int i = 0; i < 35 && !s.wayActive; i++)
                    {
                        s.waysRandom = UnityEngine.Random.Range(1, x.ways + 1);
                        if (s.waysRandom > 4) continue;
                        Transform w = Way(x, s.waysRandom);
                        if (w != c.wayPoint2 && Vector3.Dot(lhs, at - w.position) > -10f) s.wayActive = true;
                    }
                }
            }
            if (s.waysRandom >= 1 && s.waysRandom <= 4)
            {
                Transform w = Way(x, s.waysRandom);
                s.wayMove = int.Parse(w.name) > 1 ? CarController.WayMove.Left : CarController.WayMove.Right;
                c.wayPoint = w;
                c.myStatue = w.GetComponent<TrafficWaypoint>().current;
                s.wayActive = false;
            }
            return c.wayPoint;
        }

        static readonly float[] efficiency = new float[22]
        {
            0.6f, 0.65f, 0.7f, 0.75f, 0.8f, 0.85f, 0.9f, 1f, 1f, 0.95f,
            0.8f, 0.7f, 0.6f, 0.5f, 0.45f, 0.4f, 0.36f, 0.33f, 0.3f, 0.2f,
            0.1f, 0.05f
        };

        static void ShiftUp(Car s, CarController c)
        {
            float t = Time.timeSinceLevelLoad;
            if (!(t < s.shiftDelay) && c.currentGear < c.gears.Length - 1) { c.currentGear++; s.shiftDelay = t + 1f; }
        }
        static void ShiftDown(Car s, CarController c)
        {
            float t = Time.timeSinceLevelLoad;
            if (!(t < s.shiftDelay) && c.currentGear > 0) { c.currentGear--; s.shiftDelay = t + 0.1f; }
        }

        static float Lerp(float a, float b, float t) { return a + (b - a) * (t < 0f ? 0f : t > 1f ? 1f : t); }

        static void CarFixed(CarController c)
        {
            Car s = Get(c);
            float dt = Time.fixedDeltaTime;
            if (!s.centreSet || s.centre != c.shiftCentre)
            {
                s.body.centerOfMass = s.centre = c.shiftCentre;
                s.centreSet = true;
            }
            if (c.checkForActive == null || c.checkForActive.activeSelf)
            {
                if (c.carMode == CarMode.Player)
                {
                    s.steer = Input.GetAxis("Horizontal");
                    s.accel = Input.GetAxis("Vertical");
                    s.brake = Input.GetButton("Jump");
                }
                else if (c.carMode == CarMode.AICar) s.accel = !s.brake ? c.pointspeed / s.rotateSpeed / 250f : 0f;
                else if (c.carMode == CarMode.Empty) s.accel = 0f;
            }
            float accel = s.accel, speed = c.speed;
            bool brake = s.brake;
            if (c.automatic)
            {
                if (c.currentGear == 1 && accel < 0f) { if (speed < 5f) ShiftDown(s, c); }
                else if (c.currentGear == 0 && accel > 0f) { if (speed < 5f) ShiftUp(s, c); }
                else if (c.motorRPM > c.shiftUpRPM && accel > 0f && !brake) ShiftUp(s, c);
                else if (c.motorRPM < c.shiftDownRPM && c.currentGear > 1) ShiftDown(s, c);
            }
            Vector3 centre = c.shiftCentre;
            if (c.currentGear == 0)
            {
                centre.z = (0f - accel) / 3f;
                if (speed < c.gears[0] * -10f) s.accel = accel = 0f - accel;
            }
            else centre.z = (0f - accel / (float)c.currentGear) / 2f;
            centre.x = 0f - Mathf.Clamp(s.steer * (speed / 100f), -0.1f, 0.1f);
            s.wantedRPM = 5500f * accel * 0.1f + s.wantedRPM * 0.9f;

            float rpmSum = 0f;
            int motors = 0;
            Wheel[] wheels = s.w;
            for (int i = 0; i < wheels.Length; i++)
            {
                Wheel w = wheels[i];
                WheelCollider col = w.col;
                bool rear = i >= 2;
                float rpm = col.rpm;
                w.rpmNow = rpm;
                if (w.motor)
                {
                    if (brake && c.currentGear < 2)
                    {
                        rpmSum += accel * c.idleRPM;
                        centre.z = rpmSum > 1f ? Mathf.PingPong(Time.time * (accel * 10f), 1f) - 0.5f : 0f;
                    }
                    else rpmSum += rpm;
                    motors++;
                }
                if (brake || accel < 0f)
                {
                    if (accel < 0f || rear)
                    {
                        s.brackF = brake && accel > 0f ? Lerp(s.brackF, 10f, accel * dt) : Lerp(s.brackF, 5f, 0.2f * dt);
                        s.wantedRPM = 0f;
                        if (w.brake != c.brakeTorque) col.brakeTorque = w.brake = c.brakeTorque;
                        w.rotation = s.curRotation;
                    }
                }
                else
                {
                    float b = accel == 0f ? 200f : 1f;
                    if (w.brake != b) col.brakeTorque = w.brake = b;
                    s.brackF = Lerp(s.brackF, !(speed > 1f) ? 0f : !(speed > 20f) ? 3f : 1f, 0.01f);
                    s.curRotation = w.rotation;
                }
                // brackF creeps towards its target: a change under 0.2% is
                // not worth handing two curves to PhysX
                float stiff = c.stiffness / s.brackF;
                if (stiff != w.stiff && !(Mathf.Abs(stiff - w.stiff) < 0.002f * w.stiff))
                {
                    w.stiff = stiff;
                    w.fwd.stiffness = stiff; col.forwardFriction = w.fwd;
                    w.side.stiffness = stiff; col.sidewaysFriction = w.side;
                }
                w.rotation = Mathf.Repeat(w.rotation + dt * rpm * 360f / 60f, 360f);

                bool seen = w.r == null || w.r.isVisible;
                bool loud = (brake || s.brackF > 3f || accel < 0f) && speed > 10f;
                if (!seen && !loud && s.skid != null && s.skidQuiet) continue;
                WheelHit hit;
                bool ground = col.GetGroundHit(out hit);
                if (ground)
                {
                    if (s.skid == null)
                    {
                        GameObject go = new GameObject("AudioBreak");
                        go.transform.parent = s.t;
                        go.transform.localPosition = Vector3.zero;
                        s.skid = go.AddComponent<AudioSource>();
                        s.skid.clip = c.brakeSound;
                    }
                    if (loud)
                    {
                        if (accel < 0f || rear)
                        {
                            if (!s.skid.isPlaying) s.skid.Play();
                            s.skid.volume = Mathf.Clamp(speed / 25f, 0f, 1f);
                            s.skidQuiet = false;
                        }
                    }
                    else if (!s.skidQuiet)
                    {
                        float vol = Lerp(s.skid.volume, 0f, 0.1f);
                        if (vol < 0.001f) { vol = 0f; s.skidQuiet = true; }
                        s.skid.volume = vol;
                    }
                }
                if (!seen) continue;
                w.t.localRotation = Quaternion.Euler(w.rotation, w.steer, 0f);
                Vector3 p = w.t.localPosition;
                if (ground)
                {
                    p.y -= (w.t.position.y - hit.point.y) / s.scale - w.radius;
                    p.y = Mathf.Clamp(p.y, -10f, w.curY);
                }
                else p.y = w.startPos.y - c.suspensionDistance;
                w.t.localPosition = p;
            }
            c.shiftCentre = centre;

            if (motors > 1) rpmSum /= (float)motors;
            c.motorRPM = 0.95f * c.motorRPM + 0.05f * Mathf.Abs(rpmSum * c.gears[c.currentGear]);
            if (c.motorRPM > 5500f) c.motorRPM = 5200f;
            int step = Mathf.Clamp((int)(c.motorRPM / 250f), 0, efficiency.Length - 1);
            float push = c.torque * c.gears[c.currentGear] * efficiency[step];
            float wanted = Mathf.Abs(s.wantedRPM);
            for (int i = 0; i < wheels.Length; i++)
            {
                Wheel w = wheels[i];
                if (w.motor)
                {
                    float t = Mathf.Abs(w.rpmNow) > wanted ? 0f : !brake ? w.torque * 0.9f + push * 0.1f : w.torque;
                    if (t != w.torque) w.col.motorTorque = w.torque = t;
                }
                float a = w.steer;
                if (c.carMode == CarMode.Player)
                    a = brake ? Lerp(w.steer, s.steer * w.maxSteer, 0.02f)
                              : s.steer * (w.maxSteer / Mathf.Clamp(speed / s.scale / c.maxSteerAngle, 1f, c.maxSteerAngle));
                else if (c.carMode == CarMode.AICar) a = s.steer * w.maxSteer;
                else if (c.carMode == CarMode.Empty) a = 0f;
                if (a != w.steer) w.col.steerAngle = w.steer = a;
            }
            if (s.engine != null)
            {
                float pitch = Mathf.Clamp(1f + (c.motorRPM - c.idleRPM) / (c.shiftUpRPM - c.idleRPM) * 0.5f, 1f, 10f);
                if (Mathf.Abs(pitch - s.pitch) > 0.002f) s.engine.pitch = s.pitch = pitch;
                float vol = s.engine.volume;
                if (vol != 1f) s.engine.volume = Mathf.MoveTowards(vol, 1f, 0.02f);
            }
        }

        // ---- putting cars back on the road around the player

        class Point { public Vector3 at; public GameObject go; public Collider col; public bool on; public TrafficWaypoint road; public SpawnCarParked parked; }
        static Point[] points;
        static InstantiateAICar spawner; static AIContoller spawnAi; static Transform spawnT;

        static void Spawn(InstantiateAICar me)
        {
            if ((object)spawner != (object)me || points == null)
            {
                spawner = me;
                spawnAi = (AIContoller)F(me, "ACScript");
                spawnT = me.transform;
                List<Point> l = new List<Point>();
                foreach (Obj o in Resources.FindObjectsOfTypeAll(typeof(TrafficWaypoint))) Add(l, (Component)o);
                foreach (Obj o in Resources.FindObjectsOfTypeAll(typeof(SpawnCarParked))) Add(l, (Component)o);
                points = l.ToArray();
                // Their colliders are trigger volumes only the game's own
                // version of this method looked for (OverlapSphere); without
                // them PhysX has some 180 shapes less to test the cars against.
                int on = 0, trig = 0;
                foreach (Point p in points) if (p.on) { on++; if (p.col.isTrigger) { trig++; p.col.enabled = false; } }
                Native.Log("traffic: colliders " + on + ", triggers " + trig + ", layer " + (points.Length > 0 ? points[0].go.layer : -1));
                Native.Log("traffic: " + points.Length + " spawn points, at most " + spawnAi.maxCars + " cars");
            }
            AIContoller ai = spawnAi;
            if (ai.numCars >= ai.maxCars || points.Length == 0) return;
            // TrafficWaypoint.InstantiateCar leaves the last car to the parking places
            bool road = ai.numCars < ai.maxCars - 1;
            Vector3 me_ = spawnT.position;
            float big = ai.bigWaypointsDetectionArea, small = ai.smallWaypointsDetectionArea;
            big *= big; small *= small;
            int first = UnityEngine.Random.Range(0, points.Length);
            for (int k = 0; k < points.Length; k++)
            {
                Point p = points[(first + k) % points.Length];
                float d = (p.at - me_).sqrMagnitude;
                if (!(d < big && d > small)) continue;
                if (p.road != null ? !road : p.parked == null) continue;
                if (p.go == null || !p.go.activeInHierarchy || !p.on || (me.layerMask.value & 1 << p.go.layer) == 0) continue;
                if (p.road != null) { p.road.InstantiateCar(); road = ai.numCars < ai.maxCars - 1; }
                else p.parked.InstantiateCar();
                if (ai.numCars >= ai.maxCars) return;
            }
        }

        static void Add(List<Point> l, Component c)
        {
            Point p = new Point();
            p.go = c.gameObject; p.col = c.collider; p.on = p.col != null && p.col.enabled; p.at = c.transform.position;
            p.road = c as TrafficWaypoint;
            p.parked = c as SpawnCarParked;
            if (p.col != null && !(p.parked != null && c.GetComponent<TrafficWaypoint>() != null)) l.Add(p);
        }
    }
}
