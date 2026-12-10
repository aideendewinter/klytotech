---
title: 6. Jac's character
summary: Make Jac's look in the character creator, from body shape to clothes, and save it as the asset the player wears.
time: 20 minutes
---

In this chapter you make Jac: a young adult with warm brown skin, curly
dark hair, a blue T-shirt, dark trousers and pale shoes. The character
creator works like the ones in role-playing games: sliders and pickers for
the body, face, skin, hair and clothes, and the editor builds the
animated, skinned figure from them.

:::shot characters
Seven characters made with the character creator standing in a row on the Meadow's grass
caption: Characters from the creator. Each is one small asset.
:::

## Make the character

1. Open **View > Character**. Type `jac` into the name field and click
   **New Character**. The panel opens `characters/jac.kchar` with a default
   figure in its preview.
2. Set **Seed** to `4866371`. The seed places the small details, such as
   where the freckles fall.

:::shot walkthrough-character-panel
The Character panel with Jac open: the front view of the figure, the Body group's sliders, and the Clothing group below
caption: The Character panel. Every slider names both its ends.
:::

## Shape and colour

The panel has a section per group. Set:

| Group | Control | Value |
| --- | --- | --- |
| Body | Presentation | 0.25 |
| Body | Height | 1.65 |
| Body | Muscle | 0.40 |
| Proportions | Shoulder width | 0.10 |
| Proportions | Hip width | -0.30 |
| Proportions | Leg length | 0.20 |
| Proportions | Arm length | 0.15 |
| Proportions | Neck length | 0.35 |
| Proportions | Neck thickness | -0.20 |
| Fat distribution | Hips and seat | -0.20 |
| Fat distribution | Thighs | -0.30 |
| Fat distribution | Face fullness | 0.30 |
| Face | Face width | 0.25 |
| Face | Mid-face projection | -0.30 |
| Face | Face breadth | 0.40 |
| Eyes | Eye size | 0.80 |
| Eyes | Eye spacing | 0.30 |
| Eyes | Resting gaze | 0.15 |
| Nose | Nose width | 0.50 |
| Nose | Nose bridge | 0.20 |
| Mouth | Mouth width | -0.20 |
| Mouth | Upper lip | -0.30 |
| Mouth | Lower lip | -0.20 |
| Jaw and chin | Chin length | 0.20 |
| Jaw and chin | Chin width | 0.30 |
| Skin | Skin tone | 0.62 |
| Skin | Undertone | Warm |
| Skin features | Freckles | 0.25 |
| Hair | Hair style | Curly |
| Hair | Length | 0.30 |
| Hair | Volume | 0.35 |
| Hair | Fringe | 0.00 |
| Hair | Hair darkness | 0.95 |
| Hair | Hair warmth | 0.10 |
| Hair | Eyebrows | 0.30 |
| Eyes | Iris colour | 92, 61, 31 (a warm brown) |

A negative value moves a slider towards its left end. To type a value,
Ctrl+click the slider. Colours show their red, green and blue from 0 to
255; click a number and type over it.

## Clothes

1. Open **Clothing**. Add a **T-shirt**, **Trousers** and **Shoes**, in
   that order.
2. Set **T-shirt colour** to a mid blue (`56`, `115`, `158`),
   **Trousers colour** to a dark brown (`64`, `56`, `51`) and **Shoes
   colour** to an off-white (`217`, `209`, `191`). Leave each fabric at
   *Default*.
3. Press `Ctrl+Shift+S` (**File > Save All**) to save the character.

Every edit shows in the preview straight away, and each slider drag is one
undo step. Try **Randomize** on a new character some time: it rolls a
whole person.

## Check your work

The **Assets** panel lists `characters/jac.kchar`. The player doesn't
wear it yet: Jac's controller script in chapter 11 puts it on the player
by its name, so keep the name `jac`.

## Next

- [7. A greeter that waves](walkthrough/greeter)
- [The character creator](look/characters)
