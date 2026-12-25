"""Exercise the weapon notify in an isolated Lyra copy with the original package names."""
import argparse
import hashlib
from pathlib import Path
import re
import sys

sys.path.insert(0, str(Path(__file__).resolve().parents[1]))
from uasset_agent import Client


def main():
    parser = argparse.ArgumentParser(description=__doc__)
    parser.add_argument("--project", required=True)
    parser.add_argument("--engine", required=True)
    args = parser.parse_args()
    client = Client(args.project, args.engine)
    content = client.project.parent / "Content"
    notify = "/Game/Characters/Heroes/Mannequin/Animations/AnimNotifies/AN_PlayWeaponMontage"
    weapon = "/Game/Polynesien/Weapons/Range/Sniper/WID_Sniper"
    montages = ["/Game/Weapons/Rifle/Animations/AM_MM_Rifle_Fire",
                "/Game/Weapons/Pistol/Animations/AM_MM_Stoneflintlock_Reload"]

    def digest(asset):
        return hashlib.sha1((content / (asset[6:] + ".uasset")).read_bytes()).hexdigest()

    def call(action, **fields):
        r = client.execute(dict(action=action, **fields))
        print(action, r.get("error", "OK"), r.get("logs"), flush=True)
        assert r["ok"], (r.get("error"), r.get("diagnostics"))
        return r

    def graph(bp):
        assert bp["blueprint_type"] == "BPTYPE_Const" and bp["parent_class"] == "/Script/Engine.AnimNotify"
        assert {"MontageToPlay", "RateScale"} <= {v["name"] for v in bp["variables"]}
        g = next(g for g in bp["graphs"] if g["name"] == "Received_Notify")
        assert g["const"] and {"MontageLeader", "FollowerAnimInstance"} <= {v["name"] for v in g["locals"]}
        return g["nodes"]

    before = [digest(m) for m in montages]
    initial = call("inspect", asset=notify)
    nodes = graph(initial["blueprint"])
    setter = next(n for n in nodes if n.get("variable") == "FollowerAnimInstance" and n["class"].endswith("VariableSet"))
    play = next(n for n in nodes if n.get("function") == "Montage_Play")
    assert any(link["node"] == play["id"] for p in setter["pins"] if p["name"] == "then" for link in p["links"])

    def wire(a, output, b, input_pin):
        return {"op": "connect", "from": {"node": a, "pin": output}, "to": {"node": b, "pin": input_pin}}

    ops = [dict(op="add_node", kind="get", variable="FollowerAnimInstance", local=True, id="follower", x=512, y=320),
           dict(op="add_node", kind="macro", library="/Engine/EditorBlueprintResources/StandardMacros.StandardMacros",
                macro="IsValid", id="guard", x=780, y=96),
           dict(wire(setter["id"], "then", play["id"], "execute"), op="disconnect"),
           wire(setter["id"], "then", "guard", "exec"), wire("follower", "FollowerAnimInstance", "guard", "InputObject"),
           wire("guard", "Is Valid", play["id"], "execute")]
    request = dict(asset=notify, expected_revision=initial["revision"],
                   operations=[dict(op, graph="Received_Notify") for op in ops])
    preview = call("apply", **request)
    assert preview["dry_run"] and not preview["saved"] and digest(notify) == initial["revision"]
    equipment = call("inspect", asset=weapon)
    value = equipment["blueprint"]["defaults"]["ActorsToSpawn"]
    changed = re.sub(r"Translation=\(X=[^,]+", "Translation=(X=3.25", value, count=1)
    assert changed != value and "B_Sniper" in value
    updated = call("apply", asset=weapon, expected_revision=equipment["revision"],
                   operations=[dict(op="set_default", property="ActorsToSpawn", value=changed)])
    assert "3.25" in updated["blueprint"]["defaults"]["ActorsToSpawn"]
    assert not updated["saved"] and digest(weapon) == equipment["revision"]
    saved = call("apply", **request, dry_run=False)
    assert saved["saved"] and Path(saved["backup"]).read_bytes() and digest(notify) == saved["revision"]
    reopened = graph(call("inspect", asset=notify)["blueprint"])
    guard = next(n for n in reopened if n["id"] == saved["node_ids"]["guard"])
    assert any(link["node"] == play["id"] for p in guard["pins"] if p["name"] == "Is Valid" for link in p["links"])
    call("compile", path=notify)
    call("components", asset=notify)
    assert not call("diff", a=saved["backup"], b=notify)["identical"]
    assert [digest(m) for m in montages] == before
    for montage, name, rate in zip(montages, ("AM_Weap_Rifle_Fire", "AM_Weap_Pistol_Reload"), (1, 1.5)):
        events = call("asset_inspect", asset=montage)["notifies"]
        event = next(e for e in events if notify in e.get("class", ""))
        assert name in event["properties"]["MontageToPlay"]["value"]
        assert float(event["properties"]["RateScale"]["value"]) == rate


if __name__ == "__main__":
    main()
